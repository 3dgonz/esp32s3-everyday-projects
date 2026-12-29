/*
 * Serial screen for pocket_386.
 *
 * tiny386 tells us about every character written to the PC's text screen.
 * We keep our own copy of the screen and, every 30 ms, send only the cells
 * that changed to the terminal as ANSI escape codes. The emulator never
 * waits for the serial port: a busy screen just updates in bigger steps.
 *
 * The key parser and the code page 437 table are adapted from tiny386's
 * term.c (BSD-3-Clause, https://github.com/hchunhui/tiny386).
 */
#include <stdio.h>
#include <string.h>
#include "driver/uart.h"
#include "esp_timer.h"
#include "serial_screen.h"

#define UART UART_NUM_0
#define MAXW 132
#define MAXH 60
#define RENDER_US 30000      /* screen update interval */
#define KEY_GAP_US 9000      /* time between key events sent to the PC */
#define ESC_WAIT_US 40000    /* a lone Esc, not the start of an arrow key */

static PS2KbdState *kbd;
static uint16_t shadow[MAXH][MAXW];   /* char | attr << 8, as the PC has it */
static uint16_t sent[MAXH][MAXW];     /* what the terminal shows */
static volatile int scr_w = 80, scr_h = 25, cur_y, cur_x;
static volatile int want_full = 1;
static int shown_y = -1, shown_x = -1;

/* ---------- from the emulator (CPU task) ---------- */
static void op_set_cursor(void *o, int y, int x)
{
	cur_y = y;
	cur_x = x;
}

static void op_put_char2(void *o, int y, int x, int ch, int attr)
{
	if ((unsigned) y < MAXH && (unsigned) x < MAXW)
		shadow[y][x] = (ch & 0xff) | ((attr & 0xff) << 8);
}

static void op_refresh(void *o, const uint8_t *ram, int w, int h)
{
	int cw = w > MAXW ? MAXW : w, ch = h > MAXH ? MAXH : h;
	for (int i = 0; i < ch; i++)
		for (int j = 0; j < cw; j++) {
			const uint8_t *c = ram + (i * w + j) * 4;
			shadow[i][j] = c[0] | (c[1] << 8);
		}
	if (cw != scr_w || ch != scr_h) {
		scr_w = cw;
		scr_h = ch;
		want_full = 1;
	}
}

static VGATextOps ops = {
	.set_cursor = op_set_cursor,
	.put_char2 = op_put_char2,
	.refresh = op_refresh,
};

/* ---------- output ---------- */
static char obuf[4096];
static int olen;

static void flush_out(void)
{
	if (olen)
		uart_write_bytes(UART, obuf, olen);
	olen = 0;
}

static void out(const char *s, int n)
{
	if (olen + n > (int) sizeof(obuf))
		flush_out();
	memcpy(obuf + olen, s, n);
	olen += n;
}

static void outs(const char *s)
{
	out(s, strlen(s));
}

/* PC colour order (blue = 1) to ANSI order (red = 1) */
static const int cmap[16] = {
	0, 4, 2, 6, 1, 5, 3, 7, 8, 12, 10, 14, 9, 13, 11, 15
};

static const char *cp437gr_to_utf8[] = {
	" ", "☺", "☻", "♥", "♦", "♣", "♠", "•", // 0x00 - 0x07
	"◘", "○", "◙", "♂", "♀", "♪", "♫", "☼", // 0x08 - 0x0F
	"►", "◄", "↕", "‼", "¶", "§", "▬", "↨", // 0x10 - 0x17
	"↑", "↓", "→", "←", "∟", "↔", "▲", "▼"  // 0x18 - 0x1F
};

static const char *cp437_to_utf8[] = {
	"Ç", "ü", "é", "â", "ä", "à", "å", "ç", // 80-87
	"ê", "ë", "è", "ï", "î", "ì", "Ä", "Å", // 88-8F
	"É", "æ", "Æ", "ô", "ö", "ò", "û", "ù", // 90-97
	"ÿ", "Ö", "Ü", "¢", "£", "¥", "₧", "ƒ", // 98-9F
	"á", "í", "ó", "ú", "ñ", "Ñ", "ª", "º", // A0-A7
	"¿", "⌐", "¬", "½", "¼", "¡", "«", "»", // A8-AF
	"░", "▒", "▓", "│", "┤", "╡", "╢", "╖", // B0-B7
	"╕", "╣", "║", "╗", "╝", "╜", "╛", "┐", // B8-BF
	"└", "┴", "┬", "├", "─", "┼", "╞", "╟", // C0-C7
	"╚", "╔", "╩", "╦", "╠", "═", "╬", "╧", // C8-CF
	"╨", "╤", "╥", "╙", "╘", "╒", "╓", "╫", // D0-D7
	"╪", "┘", "┌", "█", "▄", "▌", "▐", "▀", // D8-DF
	"α", "ß", "Γ", "π", "Σ", "σ", "µ", "τ", // E0-E7
	"Φ", "Θ", "Ω", "δ", "∞", "φ", "ε", "∩", // E8-EF
	"≡", "±", "≥", "≤", "⌠", "⌡", "÷", "≈", // F0-F7
	"°", "∙", "·", "√", "ⁿ", "²", "■", "\xC2\xA0" // F8-FF
};

static void out_char(unsigned char c)
{
	if (c == 0)
		out(" ", 1);
	else if (c < 32)
		outs(cp437gr_to_utf8[c]);
	else if (c == 0x7f)
		outs("⌂");
	else if (c < 0x80)
		out((const char *) &c, 1);
	else
		outs(cp437_to_utf8[c - 0x80]);
}

static void render(void)
{
	char tmp[32];
	int full = want_full;
	want_full = 0;
	int w = scr_w, h = scr_h;
	int any = 0, last_attr = -1, py = -1, px = -1;

	if (full) {
		outs("\033[0m\033[?25l\033[2J");
		any = 1;
	}
	for (int y = 0; y < h; y++) {
		for (int x = 0; x < w; x++) {
			uint16_t v = shadow[y][x];
			if (!full && v == sent[y][x])
				continue;
			if (!any) {
				outs("\033[?25l");
				any = 1;
			}
			if (y != py || x != px) {
				out(tmp, snprintf(tmp, sizeof tmp, "\033[%d;%dH", y + 1, x + 1));
			}
			int a = v >> 8;
			if (a != last_attr) {
				int fg = cmap[a & 15], bg = cmap[(a >> 4) & 15];
				out(tmp, snprintf(tmp, sizeof tmp, "\033[0;%d;%dm",
						  fg >= 8 ? 82 + fg : 30 + fg,
						  bg >= 8 ? 92 + bg : 40 + bg));
				last_attr = a;
			}
			out_char(v & 0xff);
			sent[y][x] = v;
			py = y;
			px = x + 1;
		}
	}
	int cy = cur_y, cx = cur_x;
	if (any || cy != shown_y || cx != shown_x) {
		if (cy >= 0 && cy < h && cx >= 0 && cx < w)
			out(tmp, snprintf(tmp, sizeof tmp, "\033[%d;%dH\033[?25h", cy + 1, cx + 1));
		shown_y = cy;
		shown_x = cx;
	}
	flush_out();
}

/* ---------- input: terminal bytes -> PC scan codes ---------- */
#define KEY_NONE        0x00
#define KEY_ESC         0x01
#define KEY_BACKSPACE   0x0E
#define KEY_TAB         0x0F
#define KEY_ENTER       0x1C
#define KEY_CTRL        0x1D
#define KEY_SHIFT       0x2A
#define KEY_ALT         0x38
#define KEY_SPACE       0x39
#define KEY_CAPSLOCK    0x3A
#define KEY_F1          0x3B
#define KEY_F2          0x3C
#define KEY_F3          0x3D
#define KEY_F4          0x3E
#define KEY_F5          0x3F
#define KEY_F6          0x40
#define KEY_F7          0x41
#define KEY_F8          0x42
#define KEY_F9          0x43
#define KEY_F10         0x44
#define KEY_F11         0x57
#define KEY_F12         0x58
#define KEY_HOME        0x47
#define KEY_UP          0x48
#define KEY_PAGEUP      0x49
#define KEY_LEFT        0x4B
#define KEY_RIGHT       0x4D
#define KEY_END         0x4F
#define KEY_DOWN        0x50
#define KEY_PAGEDOWN    0x51
#define KEY_INSERT      0x52
#define KEY_DELETE      0x53

static const unsigned char ascii_to_scan[2][256] = {
	{
		['0']=0x0B, ['1']=0x02, ['2']=0x03, ['3']=0x04, ['4']=0x05,
		['5']=0x06, ['6']=0x07, ['7']=0x08, ['8']=0x09, ['9']=0x0A,
		['-']=0x0C, ['=']=0x0D, ['\t']=KEY_TAB, ['\r']=KEY_ENTER,
		['\n']=KEY_ENTER, [' ']=KEY_SPACE, [0x7F]=KEY_BACKSPACE,
		['a']=0x1E, ['b']=0x30, ['c']=0x2E, ['d']=0x20, ['e']=0x12,
		['f']=0x21, ['g']=0x22, ['h']=0x23, ['i']=0x17, ['j']=0x24,
		['k']=0x25, ['l']=0x26, ['m']=0x32, ['n']=0x31, ['o']=0x18,
		['p']=0x19, ['q']=0x10, ['r']=0x13, ['s']=0x1F, ['t']=0x14,
		['u']=0x16, ['v']=0x2F, ['w']=0x11, ['x']=0x2D, ['y']=0x15,
		['z']=0x2C,
		['[']=0x1A, [']']=0x1B, [';']=0x27, ['\'']=0x28, ['`']=0x29,
		['\\']=0x2B, [',']=0x33, ['.']=0x34, ['/']=0x35
	},
	{
		[')']=0x0B, ['!']=0x02, ['@']=0x03, ['#']=0x04, ['$']=0x05,
		['%']=0x06, ['^']=0x07, ['&']=0x08, ['*']=0x09, ['(']=0x0A,
		['_']=0x0C, ['+']=0x0D,
		['A']=0x1E, ['B']=0x30, ['C']=0x2E, ['D']=0x20, ['E']=0x12,
		['F']=0x21, ['G']=0x22, ['H']=0x23, ['I']=0x17, ['J']=0x24,
		['K']=0x25, ['L']=0x26, ['M']=0x32, ['N']=0x31, ['O']=0x18,
		['P']=0x19, ['Q']=0x10, ['R']=0x13, ['S']=0x1F, ['T']=0x14,
		['U']=0x16, ['V']=0x2F, ['W']=0x11, ['X']=0x2D, ['Y']=0x15,
		['Z']=0x2C,
		['{']=0x1A, ['}']=0x1B, [':']=0x27, ['"']=0x28, ['~']=0x29,
		['|']=0x2B, ['<']=0x33, ['>']=0x34, ['?']=0x35
	}
};

/* queue of key events: scan code, bit 8 = pressed */
static uint16_t kq[256];
static volatile uint8_t kq_head, kq_tail;   /* one writer, one reader */

static void inject_hw_key(void *unused, unsigned char scan, int pressed)
{
	uint8_t next = kq_head + 1;
	if (next == kq_tail)
		return;   /* full: drop */
	kq[kq_head] = scan | (pressed ? 0x100 : 0);
	__atomic_thread_fence(__ATOMIC_RELEASE);
	kq_head = next;
}

static void inject_key(void *s, unsigned char mod, unsigned char ch)
{
	int shift = 0;
	unsigned char scan = ascii_to_scan[0][ch];
	if (!scan) {
		scan = ascii_to_scan[1][ch];
		shift = 1;
	}
	if (!scan)
		return;
	if (mod)
		inject_hw_key(s, mod, 1);
	if (shift)
		inject_hw_key(s, KEY_SHIFT, 1);
	inject_hw_key(s, scan, 1);
	inject_hw_key(s, scan, 0);
	if (shift)
		inject_hw_key(s, KEY_SHIFT, 0);
	if (mod)
		inject_hw_key(s, mod, 0);
}

static void tap(unsigned char scan)
{
	inject_hw_key(NULL, scan, 1);
	inject_hw_key(NULL, scan, 0);
}

typedef enum { ST_NORMAL, ST_ESC, ST_CSI, ST_SS3, ST_NUM } KeyState;
static KeyState kstate = ST_NORMAL;
static int num_param;
static int64_t esc_time;
static unsigned char last_byte;

static void parse_key(unsigned char ch)
{
	switch (kstate) {
	case ST_NORMAL:
		if (ch == 0x1b) {
			kstate = ST_ESC;
			esc_time = esp_timer_get_time();
		} else if (ch == 0x1d) {          /* Ctrl-] : redraw the terminal */
			want_full = 1;
		} else if (ch == '\n' && last_byte == '\r') {
			/* CR LF from the terminal: one Enter */
		} else if (ch >= 0x01 && ch <= 0x1a &&
			   ch != 0x09 && ch != 0x0d && ch != 0x0a) {
			inject_key(NULL, KEY_CTRL, ch + 0x40);
		} else {
			inject_key(NULL, 0, ch);
		}
		break;
	case ST_ESC:
		if (ch == '[') {
			kstate = ST_CSI;
		} else if (ch == 'O') {
			kstate = ST_SS3;
		} else {
			inject_key(NULL, KEY_ALT, ch);   /* Esc x = Alt+x */
			kstate = ST_NORMAL;
		}
		break;
	case ST_CSI:
		kstate = ST_NORMAL;
		switch (ch) {
		case 'A': tap(KEY_UP); break;
		case 'B': tap(KEY_DOWN); break;
		case 'C': tap(KEY_RIGHT); break;
		case 'D': tap(KEY_LEFT); break;
		case 'H': tap(KEY_HOME); break;
		case 'F': tap(KEY_END); break;
		default:
			if (ch >= '0' && ch <= '9') {
				num_param = ch - '0';
				kstate = ST_NUM;
			}
		}
		break;
	case ST_SS3:
		kstate = ST_NORMAL;
		switch (ch) {
		case 'A': tap(KEY_UP); break;
		case 'B': tap(KEY_DOWN); break;
		case 'C': tap(KEY_RIGHT); break;
		case 'D': tap(KEY_LEFT); break;
		case 'H': tap(KEY_HOME); break;
		case 'F': tap(KEY_END); break;
		case 'P': tap(KEY_F1); break;
		case 'Q': tap(KEY_F2); break;
		case 'R': tap(KEY_F3); break;
		case 'S': tap(KEY_F4); break;
		}
		break;
	case ST_NUM:
		if (ch >= '0' && ch <= '9') {
			num_param = num_param * 10 + (ch - '0');
		} else {
			kstate = ST_NORMAL;
			if (ch != '~')
				break;
			static const unsigned char tilde[25] = {
				[1] = KEY_HOME, [2] = KEY_INSERT, [3] = KEY_DELETE,
				[4] = KEY_END, [5] = KEY_PAGEUP, [6] = KEY_PAGEDOWN,
				[7] = KEY_HOME, [8] = KEY_END,
				[11] = KEY_F1, [12] = KEY_F2, [13] = KEY_F3, [14] = KEY_F4,
				[15] = KEY_F5, [17] = KEY_F6, [18] = KEY_F7, [19] = KEY_F8,
				[20] = KEY_F9, [21] = KEY_F10, [23] = KEY_F11, [24] = KEY_F12,
			};
			if (num_param < 25 && tilde[num_param])
				tap(tilde[num_param]);
		}
		break;
	}
	last_byte = ch;
}

/* ---------- public ---------- */
void serial_screen_init(VGAState *vga, PS2KbdState *k, int baud)
{
	kbd = k;
	uart_driver_install(UART, 1024, 8192, 0, NULL, 0);
	uart_set_baudrate(UART, baud);
	vga_set_text_ops(vga, &ops, NULL);
	memset(shadow, 0, sizeof shadow);
	want_full = 1;
	/* from here on the serial port belongs to the PC's screen: stray
	   debug prints from the emulator would scramble it */
	fflush(stdout);
	freopen("/dev/null", "w", stdout);
	freopen("/dev/null", "w", stderr);
}

/* Called from the emulator's own task, between CPU steps. Only that task
   touches the emulated keyboard: feeding it from the screen task as well
   locked up tiny386's keyboard queue when keys arrived while the BIOS was
   resetting the keyboard. */
void serial_screen_feed_keys(void)
{
	static int64_t last_key;
	if (kq_tail == kq_head)
		return;
	int64_t now = esp_timer_get_time();
	if (now - last_key < KEY_GAP_US)
		return;
	uint16_t e = kq[kq_tail];
	__atomic_thread_fence(__ATOMIC_ACQUIRE);
	kq_tail++;
	ps2_put_keycode(kbd, (e & 0x100) != 0, e & 0xff);
	last_key = now;
}

void serial_screen_redraw(void)
{
	want_full = 1;
}

void serial_screen_poll(void)
{
	static int64_t last_render;
	int64_t now = esp_timer_get_time();

	uint8_t buf[64];
	int n = uart_read_bytes(UART, buf, sizeof buf, 0);
	for (int i = 0; i < n; i++)
		parse_key(buf[i]);
	if (kstate == ST_ESC && now - esc_time > ESC_WAIT_US) {
		kstate = ST_NORMAL;
		tap(KEY_ESC);
	}

	if (now - last_render >= RENDER_US) {
		render();
		last_render = now;
	}
}

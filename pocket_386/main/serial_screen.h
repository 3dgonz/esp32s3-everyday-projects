#pragma once
#include "vga.h"
#include "i8042.h"
/* Shows the emulated PC's text screen on a serial terminal (ANSI/VT100) and
   turns the terminal's keys into PC keyboard scan codes. */
void serial_screen_init(VGAState *vga, PS2KbdState *kbd, int baud);
/* call often (every millisecond or so) from one task */
void serial_screen_poll(void);
void serial_screen_redraw(void);
/* call from the emulator task between pc_step() calls */
void serial_screen_feed_keys(void);

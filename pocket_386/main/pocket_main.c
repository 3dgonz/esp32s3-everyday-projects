/*
 * pocket_386: the tiny386 PC emulator on an ESP32-S3 N16R8 with no screen.
 * The PC's text screen and keyboard go over the USB serial (COM) port to a
 * terminal program on your computer. FreeDOS boots from a floppy image kept
 * in the board's flash.
 *
 * tiny386 (BSD-3-Clause) by Chunhui He and contributors:
 * https://github.com/hchunhui/tiny386 . This file is the board glue,
 * modelled on tiny386's esp/main/esp_main.c.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdatomic.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "esp_vfs_fat.h"
#include "esp_log.h"
#include "driver/gpio.h"

#include "pc.h"
#include "ini.h"
#include "serial_screen.h"

#define TERMINAL_BAUD 115200
#define BOOT_BUTTON GPIO_NUM_0

/* ---- what tiny386 expects from the platform ---- */
uint32_t get_uticks(void)
{
	return (uint32_t) esp_timer_get_time();
}

void *bigmalloc(size_t size)
{
	void *p = heap_caps_aligned_calloc(4096, 1, size,
					   MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
	if (!p) {
		fprintf(stderr, "out of PSRAM (%u bytes)\n", (unsigned) size);
		abort();
	}
	return p;
}

/* small, long-lived objects: tiny386 puts them in the unused VGA hole of the
   PC's own RAM (0xa0020-0xc0000), like the upstream ESP32 port does */
static char *pcram;
static long pcram_off, pcram_len;
void pcmalloc_init(void *ptr, long len)
{
	pcram = ptr;
	pcram_len = len;
	pcram_off = 0;
}

void *pcmalloc(long size)
{
	size = (size + 31) / 32 * 32;
	if (pcram && pcram_off + size <= pcram_len) {
		void *ret = pcram + pcram_off;
		pcram_off += size;
		return ret;
	}
	void *p = heap_caps_malloc(size, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
	if (!p)
		p = heap_caps_malloc(size, MALLOC_CAP_SPIRAM);
	if (!p)
		abort();
	return p;
}

int load_rom(void *phys_mem, const char *file, uword addr, int backward)
{
	FILE *fp = fopen(file, "rb");
	if (!fp) {
		fprintf(stderr, "cannot open %s\n", file);
		abort();
	}
	fseek(fp, 0, SEEK_END);
	int len = ftell(fp);
	rewind(fp);
	fread((char *) phys_mem + (backward ? addr - len : addr), 1, len, fp);
	fclose(fp);
	return len;
}

/* the NE2000 network card is emulated but not connected to anything here */
void (*_Atomic esp32_send_packet)(uint8_t *buf, int size);

/* raw SD card disks ("/dev/mmcblk0") are not supported: no SD slot */
void *rawsd;

/* graphics modes are drawn into a frame buffer nobody looks at */
static void redraw(void *opaque, int x, int y, int w, int h)
{
}

/* ---- tasks ---- */
static PC *pc;

static void cpu_task(void *arg)
{
	pc->boot_start_time = get_uticks();
	while (pc->shutdown_state != 8) {
		pc_step(pc);
		serial_screen_feed_keys();
	}
	fprintf(stderr, "PC powered off\n");
	vTaskDelete(NULL);
}

static void screen_task(void *arg)
{
	int64_t last_vga = 0;
	int button_was = 1;
	for (;;) {
		int64_t now = esp_timer_get_time();
		if (now - last_vga >= 10000) {
			pc_vga_step(pc);   /* cursor blink, text refresh */
			last_vga = now;
		}
		serial_screen_poll();
		int b = gpio_get_level(BOOT_BUTTON);
		if (!b && button_was)
			serial_screen_redraw();   /* BOOT: send the whole screen again */
		button_was = b;
		vTaskDelay(1);
	}
}

void app_main(void)
{
	esp_log_level_set("*", ESP_LOG_WARN);
	gpio_set_direction(BOOT_BUTTON, GPIO_MODE_INPUT);
	gpio_pullup_en(BOOT_BUTTON);

	const esp_vfs_fat_mount_config_t mcfg = {
		.max_files = 6,
		.format_if_mount_failed = false,
		.allocation_unit_size = 4096,
	};
	static wl_handle_t wl;
	if (esp_vfs_fat_spiflash_mount_rw_wl("/fs", "storage", &mcfg, &wl) != ESP_OK) {
		fprintf(stderr, "cannot mount the storage partition\n");
		return;
	}

	static PCConfig conf;
	memset(&conf, 0, sizeof(conf));
	conf.mem_size = 4 * 1024 * 1024;
	conf.vga_mem_size = 256 * 1024;
	conf.width = 640;
	conf.height = 400;
	conf.cpu_gen = 3;
	conf.fpu = 0;
	if (ini_parse("/fs/pc.ini", parse_conf_ini, &conf) != 0) {
		fprintf(stderr, "cannot read /fs/pc.ini\n");
		return;
	}
	printf("pocket_386: %d KB RAM, %d86, floppy %s\n",
	       (int) (conf.mem_size / 1024), conf.cpu_gen,
	       conf.fdd[0] ? conf.fdd[0] : "-");

	u8 *fb = bigmalloc(conf.width * conf.height * (BPP / 8));
	pc = pc_new(redraw, NULL, fb, &conf);
	serial_screen_init(pc->vga, pc->kbd, TERMINAL_BAUD);
	load_bios_and_reset(pc);

	xTaskCreatePinnedToCore(cpu_task, "pc_cpu", 8192, NULL, 3, NULL, 1);
	xTaskCreatePinnedToCore(screen_task, "pc_screen", 6144, NULL, 2, NULL, 0);
}

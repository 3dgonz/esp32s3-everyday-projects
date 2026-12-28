/*
 * bach_watch: check on a place you are not at (the bach, the garage, the
 * sleepout) from any browser, anywhere, through bitBang. No port forwarding,
 * no cloud account, no app.
 *
 * The page shows:
 *   - how long the power has been on, and how many power cuts the board has
 *     seen (a power-on or brown-out reset counts as one; a crash or a restart
 *     from the browser does not). On the ESP32-S3 the RST button and the
 *     USB-serial auto-reset also report "power on", so they count too;
 *   - the ESP32-S3's own temperature sensor. It measures the chip, and with
 *     Wi-Fi on the chip runs far warmer than the room (about 45 C on our
 *     bench). Watch it for big changes; add a real sensor for room readings;
 *   - Wi-Fi signal and free memory.
 * The owner link can switch the board's RGB LED on (GPIO48) to check you have
 * the right board, or to give someone at the bach a sign.
 *
 * Board: YD-ESP32-23 (ESP32-S3 N16R8). bitBang needs PSRAM.
 * Licence: MIT. bitBang itself is MIT (github.com/richlegrand/bitbang-esp32).
 */
#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "nvs.h"
#include "driver/temperature_sensor.h"
#include "led_strip.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "bitbang.h"
#include "bitbang_settings.h"

/* 0-255. The LED is very bright at full power; 40 is plenty indoors.
 * Set it to 0 to keep the LED dark (we did for night-time testing). */
#ifndef LED_LEVEL
#define LED_LEVEL 40
#endif
#define LED_GPIO 48

static const char *TAG = "bach";

static temperature_sensor_handle_t s_tsens;
static led_strip_handle_t s_led;
static bool s_led_on;
static uint32_t s_boots, s_power_cuts;
static const char *s_reset_why = "unknown";

/* ---------- facts about the board ---------- */

static float chip_temp_c(void)
{
    float t = 0;
    if (s_tsens == NULL || temperature_sensor_get_celsius(s_tsens, &t) != ESP_OK) {
        return -99.0f;
    }
    return t;
}

static int wifi_rssi(void)
{
    wifi_ap_record_t ap;
    return esp_wifi_sta_get_ap_info(&ap) == ESP_OK ? ap.rssi : 0;
}

static const char *reset_name(esp_reset_reason_t r)
{
    switch (r) {
    case ESP_RST_POWERON:  return "power on";
    case ESP_RST_BROWNOUT: return "brown-out (power dipped)";
    case ESP_RST_SW:       return "restart from software";
    case ESP_RST_PANIC:    return "crash";
    case ESP_RST_INT_WDT:
    case ESP_RST_TASK_WDT:
    case ESP_RST_WDT:      return "watchdog";
    case ESP_RST_EXT:      return "reset button";
    case ESP_RST_USB:      return "USB reset";
    default:               return "other";
    }
}

/* Counts boots and power cuts in NVS, so they survive the power going off. */
static void count_boot(void)
{
    esp_reset_reason_t why = esp_reset_reason();
    s_reset_why = reset_name(why);
    nvs_handle_t h;
    if (nvs_open("bach", NVS_READWRITE, &h) != ESP_OK) {
        return;
    }
    nvs_get_u32(h, "boots", &s_boots);
    nvs_get_u32(h, "cuts", &s_power_cuts);
    s_boots++;
    if (why == ESP_RST_POWERON || why == ESP_RST_BROWNOUT) {
        s_power_cuts++;
    }
    nvs_set_u32(h, "boots", s_boots);
    nvs_set_u32(h, "cuts", s_power_cuts);
    nvs_commit(h);
    nvs_close(h);
}

static void led_show(void)
{
    if (s_led == NULL) {
        return;
    }
    if (s_led_on) {
        led_strip_set_pixel(s_led, 0, 0, LED_LEVEL, LED_LEVEL / 2); /* teal */
        led_strip_refresh(s_led);
    } else {
        led_strip_clear(s_led);
    }
}

/* ---------- the page and its JSON ---------- */

static const char PAGE[] =
    "<!doctype html><meta charset=utf-8>"
    "<meta name=viewport content='width=device-width,initial-scale=1'>"
    "<title>Bach watch</title>"
    "<style>body{font:17px/1.5 system-ui,sans-serif;margin:0;padding:1.5rem;"
    "max-width:30rem;color-scheme:light dark}"
    "dl{display:grid;grid-template-columns:auto 1fr;gap:.4rem 1rem}"
    "dt{opacity:.7}dd{margin:0;font-weight:600}small{opacity:.7}</style>"
    "<h1>Bach watch</h1>"
    "<dl>"
    "<dt>Power on for</dt><dd id=up>-</dd>"
    "<dt>Last start</dt><dd id=why>-</dd>"
    "<dt>Power cuts seen</dt><dd id=cuts>-</dd>"
    "<dt>Chip temperature</dt><dd id=temp>-</dd>"
    "<dt>Wi-Fi signal</dt><dd id=rssi>-</dd>"
    "<dt>Free memory</dt><dd id=heap>-</dd>"
    "</dl>"
    "<p><small>Chip temperature runs well above the room (ours sat near 45 "
    "\u00b0C on the bench), so watch it for big changes. "
    "Updated every 5 s. <a href='/*settings'>Settings</a> has the LED switch "
    "(owner link only).</small></p>"
    "<script>"
    "function dur(s){var d=Math.floor(s/86400),h=Math.floor(s%86400/3600),"
    "m=Math.floor(s%3600/60);return(d?d+' d ':'')+h+' h '+m+' min'}"
    "async function tick(){try{var r=await fetch('/api/status',{cache:'no-store'});var j=await r.json();"
    "up.textContent=dur(j.uptime_s);why.textContent=j.reset;"
    "cuts.textContent=j.power_cuts+' (in '+j.boots+' starts)';"
    "temp.textContent=j.chip_c.toFixed(1)+' \\u00b0C';"
    "rssi.textContent=j.rssi+' dBm';heap.textContent=Math.round(j.heap/1024)+' KB'"
    "}catch(e){up.textContent='no answer'}}"
    "tick();setInterval(tick,5000)"
    "</script>";

static esp_err_t root_get(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html");
    return httpd_resp_send(req, PAGE, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t status_get(httpd_req_t *req)
{
    char buf[256];
    int n = snprintf(buf, sizeof buf,
        "{\"uptime_s\":%lld,\"reset\":\"%s\",\"boots\":%lu,\"power_cuts\":%lu,"
        "\"chip_c\":%.1f,\"rssi\":%d,\"heap\":%u,\"led\":%s}",
        esp_timer_get_time() / 1000000, s_reset_why,
        (unsigned long) s_boots, (unsigned long) s_power_cuts,
        chip_temp_c(), wifi_rssi(),
        (unsigned) heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
        s_led_on ? "true" : "false");
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, buf, n);
}

static httpd_handle_t page_start(void)
{
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.max_uri_handlers = 2 + 1;   /* + bitBang's /favicon.ico */
    httpd_handle_t server = NULL;
    ESP_ERROR_CHECK(httpd_start(&server, &cfg));
    const httpd_uri_t root = { .uri = "/", .method = HTTP_GET, .handler = root_get };
    const httpd_uri_t status = { .uri = "/api/status", .method = HTTP_GET,
                                 .handler = status_get };
    ESP_ERROR_CHECK(httpd_register_uri_handler(server, &root));
    ESP_ERROR_CHECK(httpd_register_uri_handler(server, &status));
    return server;
}

/* ---------- settings: live rows plus the LED switch ---------- */

static long temp_get(void) { return (long) (chip_temp_c() + 0.5f); }
static long cuts_get(void) { return (long) s_power_cuts; }
static bool led_get(void) { return s_led_on; }

static esp_err_t led_set(bool v, char *err, size_t errlen)
{
    (void) err; (void) errlen;
    s_led_on = v;
    led_show();
    ESP_LOGI(TAG, "LED %s from the browser", v ? "on" : "off");
    return ESP_OK;
}

static const bitbang_setting_t SETTINGS[] = {
    { .key = "chip_temp", .type = BITBANG_SETTING_INT, .group = "Bach",
      .name = "Chip temperature", .unit = "\xC2\xB0" "C", .live = true,
      .get_int = temp_get },
    { .key = "power_cuts", .type = BITBANG_SETTING_INT, .group = "Bach",
      .name = "Power cuts seen", .live = true, .get_int = cuts_get },
    /* Not .guest, so only the owner link can switch it. no_save: after a
       power cut the LED starts dark. */
    { .key = "led", .type = BITBANG_SETTING_BOOL, .group = "Bach",
      .name = "Light the board's LED", .no_save = true,
      .get_bool = led_get, .set_bool = led_set },
};

/* ---------- startup ---------- */

static void on_state(bitbang_state_t state, void *user)
{
    (void) user;
    if (state == BITBANG_STATE_CONNECTED) {
        ESP_LOGI(TAG, "reachable from anywhere (links printed above, serial only)");
    } else if (state == BITBANG_STATE_DISCONNECTED) {
        ESP_LOGW(TAG, "lost the signalling server; bitBang will retry");
    }
}

void app_main(void)
{
    ESP_ERROR_CHECK(bitbang_nvs_init());
    count_boot();
    ESP_LOGI(TAG, "start %lu, reason: %s, power cuts so far: %lu",
             (unsigned long) s_boots, s_reset_why, (unsigned long) s_power_cuts);

    temperature_sensor_config_t tcfg = TEMPERATURE_SENSOR_CONFIG_DEFAULT(-10, 80);
    if (temperature_sensor_install(&tcfg, &s_tsens) == ESP_OK) {
        temperature_sensor_enable(s_tsens);
    }

    led_strip_config_t lcfg = { .strip_gpio_num = LED_GPIO, .max_leds = 1 };
    led_strip_rmt_config_t rcfg = { .resolution_hz = 10 * 1000 * 1000 };
    if (led_strip_new_rmt_device(&lcfg, &rcfg, &s_led) == ESP_OK) {
        led_strip_clear(s_led);
    }

    bitbang_config_t cfg = BITBANG_CONFIG_DEFAULT();
    cfg.on_state = on_state;
    ESP_ERROR_CHECK(bitbang_init(&cfg));           /* NVS identity, Wi-Fi */

    httpd_handle_t server = page_start();
    ESP_ERROR_CHECK(bitbang_settings_register(SETTINGS,
                    sizeof SETTINGS / sizeof SETTINGS[0],
                    BITBANG_SETTINGS_INIT_AS_FOUND));
    ESP_ERROR_CHECK(bitbang_start(server));

    /* One line a minute in the console page: a small history you can read
       from anywhere with the owner link. */
    while (1) {
        ESP_LOGI(TAG, "up %llds, chip %.1f C, rssi %d dBm, heap %u",
                 esp_timer_get_time() / 1000000, chip_temp_c(), wifi_rssi(),
                 (unsigned) heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
        vTaskDelay(pdMS_TO_TICKS(60000));
    }
}

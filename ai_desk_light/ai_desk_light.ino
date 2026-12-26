// AI desk light: let an AI assistant (Claude, ChatGPT, a local model) drive the
// YD-ESP32-23's onboard RGB LED through the Device Context Protocol (DCP),
// with the safety checks done by the DCP Bridge on your computer.
//
// Two ways to connect:
//   * USB (default, no secrets.h): DCP frames over the COM port at 115200.
//     Nothing else is printed on that port, so the frames stay clean.
//   * Wi-Fi (secrets.h with WIFI_SSID, WIFI_PASSWORD and DCP_WIRE_SECRET_HEX):
//     DCP frames over TCP port 7070, every frame signed with HMAC-SHA256.
//     The COM port then carries a plain-text log of what the light did.
//
// The DCP library files (DCP.*, DCPCrypto.*) are copied unchanged from
// https://github.com/device-context-protocol/dcp (MIT, see DCP_LICENSE.txt).
//
// Board: YD-ESP32-23 (ESP32-S3 N16R8), RGB LED on GPIO48.
// Arduino core 3.x, FQBN esp32:esp32:esp32s3 (PSRAM=opi, FlashSize=16M).

#include <WiFi.h>
#include "DCP.h"

#if __has_include("secrets.h")
#include "secrets.h"
#endif

#ifndef RGB_PIN
#define RGB_PIN 48
#endif
// Hardware ceiling: 100 % brightness from the AI = this many of 255 on the LED.
// The WS2812 on these boards is painfully bright at full power.
#ifndef LED_CEILING
#define LED_CEILING 64
#endif
#define DCP_TCP_PORT 7070

// ----- light state -----
static uint8_t  g_r = 255, g_g = 160, g_b = 60;   // warm white
static float    g_level = 0.0f;                   // percent, starts off
static char     g_label[25] = "";
static uint32_t g_blinks_left = 0, g_blink_period = 0, g_blink_next = 0;
static bool     g_blink_on = false;
static uint32_t g_calls = 0;
static bool     g_log = false;                    // true only in Wi-Fi mode

static void logf_(const char* fmt, ...) {
    if (!g_log) return;
    char buf[160];
    va_list ap; va_start(ap, fmt); vsnprintf(buf, sizeof buf, fmt, ap); va_end(ap);
    Serial.println(buf);
}

static void led_show(bool on) {
    float k = on ? (g_level / 100.0f) * (LED_CEILING / 255.0f) : 0.0f;
    uint8_t r = (uint8_t)(g_r * k + 0.5f), g = (uint8_t)(g_g * k + 0.5f), b = (uint8_t)(g_b * k + 0.5f);
    rgbLedWrite(RGB_PIN, r, g, b);
    logf_("LED -> %u,%u,%u", r, g, b);
}

// Read the params map. Unknown keys are skipped; the Bridge has already
// rejected them, so this only matters if a frame bypassed the Bridge.
static bool key_is(const char* k, size_t n, const char* want) {
    return n == strlen(want) && memcmp(k, want, n) == 0;
}

// ----- intent handlers (keep names in sync with desk_light.yaml) -----
static dcp::Status h_set_colour(uint8_t kind, dcp::CborReader& p, dcp::CborMap& reply, void*) {
    int64_t r = g_r, g = g_g, b = g_b;
    while (p.remaining() > 0) {
        const char* k; size_t n;
        if (!p.next_key(&k, &n)) return dcp::STATUS_DENIED;
        if      (key_is(k, n, "r")) { if (!p.read_int(&r)) return dcp::STATUS_RANGE; }
        else if (key_is(k, n, "g")) { if (!p.read_int(&g)) return dcp::STATUS_RANGE; }
        else if (key_is(k, n, "b")) { if (!p.read_int(&b)) return dcp::STATUS_RANGE; }
        else p.skip();
    }
    // Second line of defence: the device checks ranges too.
    if (r < 0 || r > 255 || g < 0 || g > 255 || b < 0 || b > 255) return dcp::STATUS_RANGE;
    if (kind == dcp::KIND_DRY_RUN) {
        reply.add_int("would_r", r); reply.add_int("would_g", g); reply.add_int("would_b", b);
        return dcp::STATUS_OK;
    }
    g_r = r; g_g = g; g_b = b; g_blinks_left = 0;
    logf_("set_colour %d,%d,%d", (int)r, (int)g, (int)b);
    led_show(true);
    return dcp::STATUS_OK;
}

static dcp::Status h_set_brightness(uint8_t kind, dcp::CborReader& p, dcp::CborMap& reply, void*) {
    double level = -1;
    while (p.remaining() > 0) {
        const char* k; size_t n;
        if (!p.next_key(&k, &n)) return dcp::STATUS_DENIED;
        if (key_is(k, n, "level")) { if (!p.read_float(&level)) return dcp::STATUS_RANGE; }
        else p.skip();
    }
    if (level < 0.0 || level > 100.0) return dcp::STATUS_RANGE;
    if (kind == dcp::KIND_DRY_RUN) { reply.add_float("would_set", level); return dcp::STATUS_OK; }
    g_level = (float)level; g_blinks_left = 0;
    logf_("set_brightness %.1f%%", level);
    led_show(true);
    return dcp::STATUS_OK;
}

static dcp::Status h_read_state(uint8_t, dcp::CborReader&, dcp::CborMap& reply, void*) {
    reply.add_int("r", g_r); reply.add_int("g", g_g); reply.add_int("b", g_b);
    reply.add_float("level", g_level);
    reply.add_string("label", g_label);
    reply.add_int("uptime_s", (int64_t)(millis() / 1000));
    reply.add_int("calls", g_calls);
    return dcp::STATUS_OK;
}

// Non-blocking: the loop keeps answering frames while it blinks.
static dcp::Status h_blink(uint8_t kind, dcp::CborReader& p, dcp::CborMap& reply, void*) {
    int64_t times = 3; double period = 300;
    while (p.remaining() > 0) {
        const char* k; size_t n;
        if (!p.next_key(&k, &n)) return dcp::STATUS_DENIED;
        if      (key_is(k, n, "times"))  { if (!p.read_int(&times))   return dcp::STATUS_RANGE; }
        else if (key_is(k, n, "period")) { if (!p.read_float(&period)) return dcp::STATUS_RANGE; }
        else p.skip();
    }
    if (times < 1 || times > 10 || period < 100 || period > 1000) return dcp::STATUS_RANGE;
    if (kind == dcp::KIND_DRY_RUN) {
        reply.add_int("would_blink", times); reply.add_int("period_ms", (int64_t)period);
        return dcp::STATUS_OK;
    }
    g_blinks_left = (uint32_t)times * 2; g_blink_period = (uint32_t)period;
    g_blink_on = false; g_blink_next = millis();
    logf_("blink %d x %d ms", (int)times, (int)period);
    return dcp::STATUS_OK;
}

static dcp::Status h_set_label(uint8_t kind, dcp::CborReader& p, dcp::CborMap& reply, void*) {
    const char* s = nullptr; size_t len = 0;
    while (p.remaining() > 0) {
        const char* k; size_t n;
        if (!p.next_key(&k, &n)) return dcp::STATUS_DENIED;
        if (key_is(k, n, "text")) { if (!p.read_string(&s, &len)) return dcp::STATUS_RANGE; }
        else p.skip();
    }
    if (!s || len > 24) return dcp::STATUS_RANGE;
    if (kind == dcp::KIND_DRY_RUN) { reply.add_int("would_len", (int64_t)len); return dcp::STATUS_OK; }
    memcpy(g_label, s, len); g_label[len] = 0;
    logf_("set_label \"%s\"", g_label);
    return dcp::STATUS_OK;
}

// Admin only. The Bridge does not grant light.admin to the AI by default,
// so this handler should never run from an AI call.
static dcp::Status h_reboot(uint8_t kind, dcp::CborReader&, dcp::CborMap& reply, void*) {
    if (kind == dcp::KIND_DRY_RUN) { reply.add_bool("would_reboot", true); return dcp::STATUS_OK; }
    logf_("reboot requested");
    Serial.flush();
    delay(50);
    ESP.restart();
    return dcp::STATUS_OK;
}

static dcp::IntentBinding bindings[] = {
    { DCP_ID("set_colour"),     h_set_colour,     nullptr },
    { DCP_ID("set_brightness"), h_set_brightness, nullptr },
    { DCP_ID("read_state"),     h_read_state,     nullptr },
    { DCP_ID("blink"),          h_blink,          nullptr },
    { DCP_ID("set_label"),      h_set_label,      nullptr },
    { DCP_ID("reboot"),         h_reboot,         nullptr },
};
static const size_t N_BINDINGS = sizeof(bindings) / sizeof(bindings[0]);

// Count calls without touching the library: wrap each handler's stream reads.
// (Simpler: count in loop when bytes arrive; good enough for a status figure.)

static dcp::DCP*  usb_dcp = nullptr;
static WiFiServer tcp_server(DCP_TCP_PORT);
static WiFiClient tcp_client;
static dcp::DCP*  tcp_dcp = nullptr;

static int hexval(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static void blink_tick() {
    if (!g_blinks_left || (int32_t)(millis() - g_blink_next) < 0) return;
    g_blink_on = !g_blink_on;
    led_show(g_blink_on);
    g_blink_next = millis() + g_blink_period;
    if (--g_blinks_left == 0) led_show(true);
}

void setup() {
    Serial.begin(115200);
    rgbLedWrite(RGB_PIN, 0, 0, 0);

#if defined(WIFI_SSID) && defined(DCP_WIRE_SECRET_HEX)
    static uint8_t secret[32];
    const char* hex = DCP_WIRE_SECRET_HEX;
    size_t slen = 0;
    for (size_t i = 0; hex[i] && hex[i + 1] && slen < sizeof secret; i += 2) {
        int hi = hexval(hex[i]), lo = hexval(hex[i + 1]);
        if (hi < 0 || lo < 0) break;
        secret[slen++] = (uint8_t)(hi << 4 | lo);
    }
    if (slen >= 16) {
        g_log = true;
        delay(300);
        Serial.println("\nai_desk_light: Wi-Fi mode, DCP over TCP with signed frames");
        WiFi.mode(WIFI_STA);
        WiFi.setHostname("ai-desk-light");
        WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
        uint32_t t0 = millis();
        while (WiFi.status() != WL_CONNECTED && millis() - t0 < 20000) delay(200);
        if (WiFi.status() == WL_CONNECTED) {
            tcp_server.begin();
            static dcp::DCP inst(tcp_client, bindings, N_BINDINGS);
            inst.set_wire_secret(secret, slen);
            tcp_dcp = &inst;
            Serial.printf("ready: %s port %d (secret %u bytes)\n",
                          WiFi.localIP().toString().c_str(), DCP_TCP_PORT, (unsigned)slen);
            return;
        }
        Serial.println("Wi-Fi failed, falling back to DCP over USB (log off)");
        g_log = false;
    }
#endif
    static dcp::DCP inst(Serial, bindings, N_BINDINGS);
    usb_dcp = &inst;
}

void loop() {
    if (tcp_dcp) {
        if (!tcp_client || !tcp_client.connected()) {
            WiFiClient c = tcp_server.accept();
            if (c) {
                tcp_client = c;
                tcp_client.setNoDelay(true);
                logf_("bridge connected from %s", tcp_client.remoteIP().toString().c_str());
            }
        }
        if (tcp_client && tcp_client.connected() && tcp_client.available()) {
            g_calls++;
            tcp_dcp->poll();
        }
    } else if (usb_dcp) {
        if (Serial.available()) g_calls++;
        usb_dcp->poll();
    }
    blink_tick();
    delay(1);
}

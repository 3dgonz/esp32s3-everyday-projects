// Copy to secrets.h (gitignored) and fill in. Up to four printers.
#pragma once
#define WIFI_SSID     "your-wifi-name"
#define WIFI_PASSWORD "your-wifi-password"

// { kind, name shown on the page, address, serial number, access code }
//  Bambu Lab: address = printer IP; serial and LAN access code from the printer's
//             screen (Settings > WLAN / Network on most models). LAN-only mode is not needed.
//  Moonraker: address = printer IP, or IP:port if Moonraker isn't on 7125;
//             leave serial "" and access code "" unless Moonraker asks for an API key.
#define PRINTERS \
  { Kind::Bambu,     "P1S",    "192.168.1.50", "01P00A000000000", "12345678" }, \
  { Kind::Moonraker, "K2 Plus", "192.168.1.51", "",                "" },

// Optional:
// #define QUIET_FROM 21          // dim from 9 pm
// #define QUIET_TO 7             // to 7 am
// #define LED_BRIGHTNESS 60      // 0-255
// #define NEARLY_DONE_MIN 10     // fast breathing in the last 10 minutes
// #define TIMEZONE "NZST-12NZDT,M9.5.0,M4.1.0/3"

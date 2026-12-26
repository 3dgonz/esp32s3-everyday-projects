// Copy to secrets.h (gitignored) to switch ai_desk_light to Wi-Fi mode.
// Without secrets.h the sketch talks DCP over the USB COM port instead.
#pragma once
#define WIFI_SSID     "your-wifi-name"
#define WIFI_PASSWORD "your-wifi-password"
// 32 random bytes as 64 hex characters. Make one with:
//   python3 -c "import secrets; print(secrets.token_hex(32))"
// Put the same string in a file (e.g. wire_secret.hex) for desk_light_mcp.py.
#define DCP_WIRE_SECRET_HEX "paste-64-hex-characters-here"

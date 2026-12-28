# bach_watch

Check on a place you're not at (the bach, the garage, the sleepout) from any
browser, anywhere. The ESP32-S3 serves a small status page through
[bitBang](https://github.com/richlegrand/bitbang-esp32): a link that opens in
any browser over a peer-to-peer WebRTC connection. No port forwarding, no
cloud account, no app.

The page shows:

- how long the power has been on, and how many power cuts the board has seen
  (kept in flash, so they survive the cut);
- the chip's own temperature (it runs well above the room: about 45 °C on our
  bench, so treat it as "something's badly wrong" rather than a thermometer);
- Wi-Fi signal and free memory.

The owner link can also switch the board's RGB LED (GPIO48) from the
Settings page. The share link sees the page but not the switch.

Write-up: <https://3dgo.co.nz/blog/esp32-s3-remote-access-bitbang-no-port-forwarding/>

## Board

YD-ESP32-23 (ESP32-S3 N16R8: 16 MB flash, 8 MB octal PSRAM). bitBang needs
PSRAM; any ESP32-S3 with octal PSRAM should work, but change the flash size in
`sdkconfig.defaults` to match yours.

## Build

ESP-IDF 5.5 or later (we used 5.5.4).

```sh
cp sdkconfig.defaults.local.example sdkconfig.defaults.local   # optional: Wi-Fi
idf.py set-target esp32s3
idf.py build flash monitor
```

Without `sdkconfig.defaults.local` the board opens a `bitbang-XXXX` access
point on first boot; join it from your phone and pick your network.

When it registers, the serial monitor prints two links in a box: the owner
link (everything, including the console, settings and restart) and the share
link (the page only). They stay the same until the flash is erased. Treat the
owner link like a key.

On our board the log comes out of the **COM** USB-C port (UART0). For the
LED to stay dark (we tested at night): `BACH_LED_LEVEL=0 idf.py build`.

## The DTLS fix (`dtls_client_role.cmake`)

With bitBang 0.2.2 as published, Chrome 159 and ego lite 0.6.6 sat on
"Negotiating connection..." and then showed "Peer connection failed". Chrome
now puts a post-quantum key share (X25519MLKEM768) in its DTLS ClientHello,
which makes it about 1.4 KB, so it arrives in two fragments, and ESP-IDF 5.5's
mbedTLS 3.6 refuses a fragmented ClientHello. ICE connects, DTLS never starts.

`dtls_client_role.cmake` changes one line in the downloaded `kvs_webrtc`
component so the board offers `a=setup:active` and becomes the DTLS client.
It then sends its own small ClientHello, and the browser answers with DTLS
1.2. It runs at configure time and is safe to run again. Remove it (and the
`include` at the bottom of `main/CMakeLists.txt`) once bitBang fixes this
upstream.

## Licence

MIT, like bitBang. bitBang bundles Amazon's KVS WebRTC SDK (Apache 2.0),
usrsctp and libsrtp (BSD 3-Clause).

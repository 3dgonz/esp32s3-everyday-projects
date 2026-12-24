# passkey_key

Two small Python helpers for an ESP32-S3 running [Pico FIDO](https://github.com/polhenarejos/pico-fido), which turns the board into a USB FIDO2 / passkey security key. Pico FIDO itself (AGPL-3.0) is not included: build it from its repository with ESP-IDF 5.5.4, or use the project's web flasher.

Write-up: [Turn an ESP32-S3 into a Passkey Security Key with Pico FIDO](https://3dgo.co.nz/blog/esp32-s3-passkey-security-key-pico-fido/)

**Before you flash:** on its first start, Pico FIDO writes two random keys into the ESP32-S3's eFuse key blocks KEY3 and KEY4 and write-protects them. That can't be undone. Press-to-confirm (the BOOT button) is off until you turn it on.

```bash
pip install fido2==2.2.1 pyscard
```

| Script | What it does |
|---|---|
| `passkey_check.py info` | What the key reports: firmware, FIDO versions, algorithms, PIN set or not |
| `passkey_check.py set-pin` | Sets the first PIN |
| `passkey_check.py test [--rounds N]` | Does what a website does: registers a passkey for a made-up site (`passkey-test.3dgo.invalid`), signs in without a username, verifies the signature, checks that a tampered signature is rejected, and times N sign-ins |
| `passkey_check.py list` / `delete-test` | Lists the passkeys stored on the key; removes the test ones |
| `key_settings.py show` | Reads Pico FIDO's board settings over the smart-card (CCID) interface |
| `key_settings.py set --press 15` | Turns on press-to-confirm: wait up to 15 s for a BOOT press. After this, changing settings needs a press too |
| `key_settings.py set --brightness 4` | LED brightness, 0 to 15 |

The PIN is read from `PASSKEY_PIN` or asked for. Plug the board in by its **USB** (native) port, not COM.

## Our results (25 December 2026, Pico FIDO 8.2, YD-ESP32-23, macOS)

- Register: 0.85 s. 20 discoverable sign-ins with PIN, each signature verified: median 639 ms (615 to 672).
- A passkey registered before a chip reset still signed in afterwards.
- With `--press 10` and no press: registration refused after about 11 s (CTAP 0x27); turning it off again refused (6985).
- Pico FIDO's own pytest suite, one full run: 258 of 297 passed, 7 skipped. The failures were tests that need the key unplugged (we reset the chip instead, and macOS often lost the connection) and the OATH tests over CCID ("transaction failed" on macOS).
- Not tested: a live website, Windows, Linux, phones, Secure Boot / Secure Lock, and pressing BOOT to approve.

MIT licence, like the rest of this repository. The settings applet's command and tag numbers come from Pico FIDO's pico-keys-sdk (`src/rescue.c`, `src/fs/phy.h`); no code from it is copied here.

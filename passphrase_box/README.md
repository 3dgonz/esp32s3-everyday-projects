# passphrase_box

An ESP32-S3 that makes Diceware-style passphrases and dice rolls, and refuses to
make any until it has checked where its random numbers come from.

Write-up: [3dgo.co.nz/blog/esp32-s3-random-number-generator-entropy](https://3dgo.co.nz/blog/esp32-s3-random-number-generator-entropy/)

## How it decides it is ready

After Blanco-Romero et al., *Entropy Bootstrapping for Wireless Embedded Systems*
(arXiv:2607.08865). The ESP32's RNG register always returns random-looking bytes,
even when none of its documented noise sources is on, so the sketch only counts
RNG bytes taken in a state it has confirmed:

| Input | What it is | Counted? |
|---|---|---|
| P | 4 KB of uninitialised SRAM at boot | no, mixed in only |
| T | microsecond timings of joining Wi-Fi | no, mixed in only |
| W | 8 KB from `esp_fill_random()` while Wi-Fi is joined (radio on), or while the SAR ADC noise source is on | yes, 256 bits, if the state held before and after |

All inputs are hashed with a tag and length, then HKDF-SHA256 turns them into a
256-bit seed for an HMAC-DRBG (NIST SP 800-90A, SHA-256). While the radio is on,
every pick also mixes in 32 fresh hardware bytes. Words come from the EFF Large
Wordlist (7,776 words, about 12.9 bits each) with rejection sampling, so there is
no modulo bias. Six words is about 77.5 bits.

## Use

- With `secrets.h` (copy `../secrets.example.h`): open `http://passphrase-box.local/`.
- Without Wi-Fi: it uses the SAR ADC noise source instead; press BOOT and read the
  passphrase on the serial monitor at 115200 baud.
- Serial commands: `new`, `dice`, `status`, `selftest`.

LED: red = not ready, dim green = ready, blue blink = new output.

The web page is plain HTTP on your own network. Anyone who can see your Wi-Fi
traffic could read a passphrase in transit, so for anything important use the
offline mode, or write it down from the serial monitor.

`host/check_drbg.py` repeats the board's self-test on a computer and checks a
few hundred passphrases and dice rolls from the board.

`sar_entropy.h` is ESP-IDF's `bootloader_random_esp32s3.c` (Apache-2.0,
Espressif), which the Arduino core doesn't include.

## Licence

Code MIT (see the repository LICENSE). `eff_wordlist.h` is the
[EFF Large Wordlist](https://www.eff.org/dice), Electronic Frontier Foundation,
[CC BY 3.0 US](https://creativecommons.org/licenses/by/3.0/us/).

# pqc_tls_bench: post-quantum TLS 1.3 handshakes on the ESP32-S3

Times full TLS 1.3 handshakes from an ESP32-S3 to a server on your own network, for a 6 × 6 matrix:

- **Key exchange:** ECDHE P-256, X25519, ML-KEM-512, ML-KEM-768, ML-KEM-1024, X25519MLKEM768 (hybrid)
- **Server certificate:** RSA-2048, ECDSA P-256, Ed25519, ML-DSA-44, ML-DSA-65, ML-DSA-87

For every combination it prints the median, mean, minimum, 95th percentile and maximum handshake time, the peak heap wolfSSL used, and the bytes sent and received. Before the handshakes it times the client's share of each key exchange with no network involved.

It reproduces the ESP32 part of Gillot, Buchanan and Turino, *Testing TLS 1.3 PQC on constrained devices and microcontrollers* (QSIoT 2026, [arXiv:2610.27766](https://arxiv.org/abs/2610.27766)) on an ESP32-S3. The code here was written from the paper's method section; none of it comes from the authors' repository. Write-up and our results: [3dgo.co.nz/blog/esp32-s3-post-quantum-tls-ml-kem](https://3dgo.co.nz/blog/esp32-s3-post-quantum-tls-ml-kem/).

## Files

| File | What it is |
|---|---|
| `pqc_tls_bench.ino` | The benchmark sketch |
| `wolfssl_settings_additions.h` | Block to paste into the wolfSSL library's `user_settings.h` |
| `servers.sh` | Makes six self-signed test certificates and starts six `openssl s_server` instances (ports 4431 to 4436) |
| `summarise.py` | Turns the serial log into Markdown tables |
| `secrets.example.h` | Copy to `secrets.h` and fill in Wi-Fi details and the server's IP address |
| `host/` | `host_check.c`: one handshake per combination from a desktop build of the same wolfSSL sources |
| `results/` | Our serial logs from a YD-ESP32-23 board and the desktop check. Read `results/README.md` first: the board run is partial |

## Run it

1. **Server.** On a computer on the same network, with OpenSSL 3.5 or newer:

   ```bash
   OPENSSL=/opt/homebrew/bin/openssl ./servers.sh
   ```

   Leave `OPENSSL=` off if your default `openssl` is new enough (`openssl version`).

2. **wolfSSL.** Install the **wolfssl** library (5.8.4) from the Arduino Library Manager. Open its `src/user_settings.h` (in `Arduino/libraries/wolfssl/`) and paste the contents of `wolfssl_settings_additions.h` just above the last block, the one that starts `#if defined(WC_16BIT_CPU)`.

3. **Sketch.** Copy `secrets.example.h` to `secrets.h`, fill it in, then build for **ESP32S3 Dev Module**, Flash 16MB, PSRAM OPI, a 3 MB app partition:

   ```bash
   arduino-cli compile --upload -p <your-port> \
     --fqbn esp32:esp32:esp32s3:FlashSize=16M,PSRAM=opi,PartitionScheme=app3M_fat9M_16MB \
     pqc_tls_bench
   ```

4. **Results.** Open the serial monitor at 115200 baud. The run starts by itself and ends with a `DONE` line. Save the output to a file and run `python3 summarise.py run.log`.

Options, as compiler flags or edits at the top of the sketch: `ITERATIONS` (default 100 handshakes per combination), `BASE_PORT` (default 4431). Add `-DPQC_BENCH_STOCK_MATH` to both the C and C++ flags to measure the wolfSSL Arduino library's default big-number code instead of its SP maths.

## Notes

- The sketch turns certificate chain checking off (`WOLFSSL_VERIFY_NONE`), as the paper does, because the test certificates are self-signed. Don't copy that into a real project.
- wolfSSL 5.8.4 uses its small, slower Curve25519 code on Xtensa chips on purpose (CVE-2025-12888, a timing side channel in the faster code when compiled for Xtensa). That is why X25519 and Ed25519 are slow here. Leave it that way.
- wolfSSL is licensed under GPLv3 (or a commercial licence from wolfSSL Inc.). The sketch in this folder is MIT like the rest of the repository, but firmware you build with wolfSSL has to follow wolfSSL's licence.

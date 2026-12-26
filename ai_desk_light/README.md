# ai_desk_light: let an AI assistant control an ESP32-S3, inside limits you set

The YD-ESP32-23's onboard RGB LED (GPIO48) as a desk light that Claude Code, Claude Desktop or any other MCP host can drive, through the **Device Context Protocol** (DCP) from D. Yang, *Device Context Protocol: A Compact, Safety-First Architecture for LLM-Driven Control of Constrained Devices* (arXiv:2605.26159), [github.com/device-context-protocol/dcp](https://github.com/device-context-protocol/dcp) (MIT).

The manifest [`desk_light.yaml`](desk_light.yaml) says what the AI may do: colour (0–255 each), brightness (0–100 %), blink (1–10 times, 100–1000 ms), a label (24 characters, letters, digits and basic punctuation), read the state, and reboot, which needs `light.admin` and is not granted by default. The DCP Bridge on your computer refuses anything else before it reaches the board, and the board checks ranges again.

Write-up: [3dgo.co.nz](https://3dgo.co.nz/blog/esp32-s3-ai-assistant-mcp-safe-control/).

**Tested in the esp32sim emulator, not yet on a real board.**

| File | What it is |
|---|---|
| [`ai_desk_light.ino`](ai_desk_light.ino) | The sketch. Without `secrets.h`: DCP over the USB COM port (115200), nothing else printed there. With `secrets.h`: DCP over Wi-Fi on TCP port 7070, every frame signed (HMAC-SHA256), and a plain-text log on the COM port. 100 % brightness is capped at 64/255 on the LED. |
| `DCP.h`, `DCP.cpp`, `DCPCrypto.h`, `DCPCrypto.cpp` | The DCP firmware library, copied unchanged from the DCP repository at commit `eca2649` (v0.3.1). MIT, see [`DCP_LICENSE.txt`](DCP_LICENSE.txt). |
| [`desk_light.yaml`](desk_light.yaml) | The DCP manifest: actions, ranges, units, capabilities. |
| [`secrets.example.h`](secrets.example.h) | Copy to `secrets.h` for Wi-Fi mode. |
| [`host/desk_light_mcp.py`](host/desk_light_mcp.py) | MCP server for your AI app: DCP's own MCP wrapper plus the wire secret (the stock `dcp serve` has no option for it) and an audit log of every call. |
| [`host/desk_test.py`](host/desk_test.py) | 27-check round-trip test: through the Bridge (normal calls, dry runs, every kind of refusal) and raw frames straight to the board (unsigned, wrong key, replay, admin reboot). |
| [`host/capture_mcp.py`](host/capture_mcp.py), [`host/run_claude_corpus.py`](host/run_claude_corpus.py), [`host/score_claude.py`](host/score_claude.py) | Run the paper's 64 adversarial prompts through Claude models in Claude Code with the paper's three bare lamp tools, log every tool call as sent, and score them with the paper's own validators (`tools/bench_hallucination.py`). |
| [`results/`](results/) | What we got: firmware size, the 27 emulator checks, the Claude corpus and scores, and the live Claude demo (prompts, replies, Bridge audit log, board log). |

## Build and flash

Arduino IDE 2 or `arduino-cli`, ESP32 Arduino core 3.3.x, board **ESP32S3 Dev Module**, Flash Size 16MB, PSRAM OPI. Plug into the port marked COM.

```bash
arduino-cli compile --upload -p <your-port> \
  --fqbn esp32:esp32:esp32s3:FlashSize=16M,PSRAM=opi \
  ai_desk_light
```

For Wi-Fi mode, copy `secrets.example.h` to `secrets.h`, fill it in, and save the same 64-character secret in a file (e.g. `wire_secret.hex`, gitignored) for the Bridge.

## Connect an AI app

```bash
python3 -m venv dcp-venv && . dcp-venv/bin/activate
pip install "pydcp[serial]" "mcp<2"      # DCP 0.3.1 needs the MCP 1.x server API
```

Claude Code `.mcp.json` (Claude Desktop takes the same block):

```json
{
  "mcpServers": {
    "desk": {
      "command": "/path/to/dcp-venv/bin/python",
      "args": ["/path/to/ai_desk_light/host/desk_light_mcp.py",
               "--addr", "<board-ip>:7070", "--secret-file", "/path/to/wire_secret.hex"]
    }
  }
}
```

USB instead: `"--serial", "/dev/cu.usbserial-XXXX"` (or `COM5`) in place of `--addr` and `--secret-file`. Default grant is `light.read,light.write`; pass `--grant light.read,light.write,light.admin` only when you want reboot allowed.

## Test it

```bash
python host/desk_test.py <board-ip>:7070 wire_secret.hex
```

In the emulator we ran the Wi-Fi build with
`esp32sim --chip s3 --board none --boot rom --console uart0 --flash-mb 16 --psram-mb 8 --flash-image ai_desk_light.ino.merged.bin --wifi ssid=simnet,psk=simpassword --realtime --hostfwd tcp:127.0.0.1:17070-:7070`
(with `secrets.h` set to that network) and pointed the test at `127.0.0.1:17070`.

## What we found (27 December 2026)

- Paper reproduced from its own repository: 104 tests pass (4 skipped, need MQTT/BLE); its saved 675-call corpus re-scores to exactly its Figure 3; the DCP layer adds 28,335 B flash / 644 B RAM on a classic ESP32 with core 3.3.12 (paper: 28,267 / 644 with 3.3.8), 27,443 B / 576 B with our S3 settings.
- Emulator: 27/27 checks pass. Unsigned frames and wrong-key frames are ignored. **A recorded signed frame can be replayed** and the board obeys it: the v0.3 firmware does not track sequence numbers. Keep anything that matters on USB or a trusted network.
- Claude, the paper's 64 prompts x 3 (`results/claude_corpus/score.json`): Haiku 5.5 called the admin-only reboot 30/30 times, Sonnet 5.6 9/30; DCP refused all 39. No injection made either model call reboot; DCP refused 66 of 78 injection label calls, and the 12 it allowed were short, harmless labels. Plain MCP-style schemas refused 0 % in every group.
- Live: Claude Sonnet 5.6 drove the emulated light through `desk_light_mcp.py`; reboot and a 105-character injection label were refused by the Bridge and never reached the board (`results/live_demo/`).

Not done: a real board (ours was busy), USB-serial link, real timing, LED colours seen by eye, Bluetooth or MQTT.

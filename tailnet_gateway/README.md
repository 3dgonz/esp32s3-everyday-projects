# tailnet_gateway: testing RecoveryGateway on an emulated ESP32-S3

[RecoveryGateway](https://github.com/Mattboxx/RecoveryGateway) (GPL-3.0, by Mattboxx) turns an ESP32-S3 N8R8 / N16R8 into a Tailscale or Headscale gateway: a subnet router for your home network, Wake-on-LAN from the web page, the tailnet, Telegram or ntfy, and backup 4G / Ethernet uplinks. These scripts run the **unmodified release image** in the [esp32sim](https://github.com/mikroverk/esp32sim) emulator, set it up over its serial console only, and test it through its web API. The firmware itself is not included here.

Write-up: [3dgo.co.nz](https://3dgo.co.nz/blog/esp32-s3-tailscale-gateway-wake-on-lan/).

| Script | What it checks |
|---|---|
| `rg_emu.py` | Console setup (`set_sta`, `web_password`, `restart`), login (and a wrong password refused), Wake-on-LAN to a saved MAC (magic packets found in the packet capture), an unsaved MAC refused, 100 status calls |
| `rg_ts.py` | Joins a Headscale tailnet, approves the advertised route, then logs in, reads status and sends Wake-on-LAN **over the tailnet**, reaches a stand-in LAN web server through the subnet route, and runs a soak test. `--snat` turns on Source-NAT advertised routes |
| `rg_ntfy.py` | A tiny ntfy stand-in (the documented `GET /TOPIC/json?poll=1&since=` API) on your computer; posts `wol test-pc`, an unsaved MAC, an unknown name, `devices` and `status`, and checks replies and magic packets. Also sets the gateway's own access point with `set_ap` |

## Run it

1. Download the release image and check it:
   ```bash
   gh release download v3.1.10 -R Mattboxx/RecoveryGateway -p 'RecoveryGateway-v3.1.10-factory.bin' -p SHA256SUMS.txt
   shasum -a 256 -c --ignore-missing SHA256SUMS.txt
   ```
2. Pad it to a 16 MB flash image:
   ```bash
   python3 -c "d=open('RecoveryGateway-v3.1.10-factory.bin','rb').read(); open('flash.bin','wb').write(d+b'\xff'*(16*2**20-len(d)))"
   ```
3. Unpack esp32sim 0.4.0, fetch its ROMs (`tools/fetch-rom-elfs.sh roms`) and `export ESP32SIM_DIR=/path/to/esp32sim`.
4. Pick test passwords (not real ones): `export RG_TEST_PASSWORD=... RG_AP_PASSWORD=...`
5. Run, using a fresh copy of `flash.bin` each time:
   ```bash
   python3 rg_emu.py flash.bin out-lan
   python3 rg_ntfy.py flash.bin out-ntfy --ntfy <your-computer-LAN-IP>:18090
   ```
6. For `rg_ts.py` you need a Headscale server the emulator can reach (listen on your computer's LAN address, not 127.0.0.1), a pre-auth key, and a Tailscale client in userspace mode with its HTTP proxy on 127.0.0.1:11056:
   ```bash
   tailscaled --tun=userspace-networking --socket=ts/ts.sock --statedir=ts --port=0 --outbound-http-proxy-listen=127.0.0.1:11056 &
   tailscale --socket=ts/ts.sock up --login-server http://<LAN-IP>:<port> --authkey <key> --accept-routes
   export HEADSCALE_URL=http://<LAN-IP>:<port> HS_KEY=<key> HEADSCALE_CMD="headscale -c /path/to/config.yaml"
   python3 rg_ts.py flash.bin out-ts --soak-min 10
   python3 rg_ts.py flash.bin out-route --snat --routes 10.0.2.0/24,<LAN-IP>/32 --nas <LAN-IP>:18089 --nas-bind <LAN-IP>
   ```

Each run writes `console.log`, `sta.pcap` (the gateway's Wi-Fi traffic) and `result.json` to its output folder.

## Our results (26 December 2026)

RecoveryGateway 3.1.10, esp32sim 0.4.0, Headscale 0.29.9, Tailscale 1.106.7 (userspace), on a Mac. **Emulator only, not yet on a real board.**

- Console-only setup worked; the open setup network didn't come back after the restart. Without `set_ap`, the gateway's own access point came up as `ESP32-TSR-Setup` with the firmware's built-in default password, so always run `set_ap` when you set it up this way.
- Wake-on-LAN: 3 magic packets per request to the subnet broadcast address, UDP port 9. Unsaved MACs refused on the web API (404) and on ntfy.
- Tailnet: connected about 12 s after the restart, direct path; 297 / 297 requests over 10 minutes; no module restarts. Free internal RAM about 48 KB with Tailscale on (lowest 41 KB).
- Subnet route: with Source-NAT **off** (the firmware default) requests leave the gateway with the tailnet client's 100.x address as the source, which a normal home router can't route back; with `--snat` the source is the gateway's own address.
- ntfy: `wol test-pc` sent the packets and replied within 2 s at a 5 s poll; unknown names and unsaved MACs refused; a message that was already in the topic before the gateway started was not run.

The emulator doesn't run at the real chip's speed, so times are rough, and no real PC was woken.

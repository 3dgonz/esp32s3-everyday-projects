#!/usr/bin/env python3
"""MCP server for the AI desk light: Claude Code / Claude Desktop (or any MCP
host) -> DCP Bridge -> board over Wi-Fi, with signed frames and an audit log.

This is DCP's own MCP wrapper (dcp.mcp_server.run_mcp_server) with two
additions the stock `dcp serve` command does not have yet:
  * the per-frame HMAC wire secret (needed when the link is Wi-Fi, not USB)
  * a JSON-lines audit log of every tool call and what the Bridge decided

usage (normally started by your MCP host, see README):
  desk_light_mcp.py --addr 192.168.x.y:7070 --secret-file wire_secret.hex \
      [--grant light.read,light.write] [--audit audit.jsonl]
Use --serial /dev/cu.usbserial-XXXX instead of --addr for the USB build.
Needs: pip install "pydcp[serial]" "mcp<2"
"""
import argparse, asyncio, json, time
from pathlib import Path

import dcp.mcp_server as M
from dcp.bridge import Bridge

HERE = Path(__file__).resolve().parent
ap = argparse.ArgumentParser()
g = ap.add_mutually_exclusive_group(required=True)
g.add_argument("--addr", help="HOST:PORT of the board in Wi-Fi mode")
g.add_argument("--serial", help="serial port of the board in USB mode")
ap.add_argument("--secret-file", help="hex wire secret (Wi-Fi mode)")
ap.add_argument("--manifest", default=str(HERE.parent / "desk_light.yaml"))
ap.add_argument("--grant", default="light.read,light.write")
ap.add_argument("--audit", default=str(HERE / "audit.jsonl"))
a = ap.parse_args()

secret = bytes.fromhex(Path(a.secret_file).read_text().strip()) if a.secret_file else None
if a.addr and not secret:
    ap.error("--addr needs --secret-file: never run DCP over Wi-Fi unsigned")


class AuditedBridge(Bridge):
    def __init__(self, *args, **kw):
        kw.setdefault("wire_secret", secret)
        kw.setdefault("timeout", 3.0)
        super().__init__(*args, **kw)

    async def call(self, intent_name, params=None, *, dry_run=False):
        r = await super().call(intent_name, params, dry_run=dry_run)
        with open(a.audit, "a") as f:
            f.write(json.dumps({"t": round(time.time(), 3), "intent": intent_name, "params": params,
                                "dry_run": dry_run, "status": r.status, "data": r.data}, default=str) + "\n")
        return r


M.Bridge = AuditedBridge
M._configure_logging()
port = f"socket://{a.addr}" if a.addr else a.serial
asyncio.run(M.run_mcp_server(Path(a.manifest), serial_port=port,
                             capabilities={c for c in a.grant.split(",") if c}))

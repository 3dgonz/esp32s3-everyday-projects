#!/usr/bin/env python3
"""Say any text on the talking board.

The board's voice reads phoneme ids, not text. This script turns your text into ids on the
computer (Piper's espeak-ng, through the sanotts package) and posts them to the board. The
board works out the speech, plays it on its speaker if it has one, and sends back a WAV.

Set up once:   pip install "sanotts[piper]"
Use:           python say.py "The kettle has boiled."
               python say.py --host 192.168.1.50 --quiet -o kettle.wav "The kettle has boiled."
               python say.py --ids "Dinner's ready."      # only print the ids
               python say.py --local -o pc.wav "..."      # synthesise on this computer instead
"""
import argparse
import sys
import urllib.request
from pathlib import Path

VOICE = "en-hfc-26k"
CACHE = Path.home() / ".cache" / "sanotts" / VOICE


def sentences(text):
    """Text -> one list of phoneme ids per sentence (start id 1 ... end id 2, no pad ids)."""
    import sanotts
    from sanotts.piper_front import PiperFront, require_piper

    require_piper(f"the {VOICE} voice")
    if not (CACHE / "piper-phoneme-config.json").is_file():
        sanotts.synthesize("Hello.", voice=VOICE)  # first use downloads the 53 KB voice and its id table
    return PiperFront(CACHE / "piper-phoneme-config.json").sentences(text)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("text")
    ap.add_argument("--host", default="talker.local", help="board name or IP address (default: %(default)s)")
    ap.add_argument("-o", "--out", help="save the WAV here")
    ap.add_argument("--quiet", action="store_true", help="don't play on the board's speaker, just return the WAV")
    ap.add_argument("--ids", action="store_true", help="print the phoneme ids and stop")
    ap.add_argument("--local", action="store_true", help="synthesise on this computer with the same voice")
    a = ap.parse_args()

    if a.local:
        import numpy as np
        import sanotts
        import wave

        audio = np.asarray(sanotts.synthesize(a.text, voice=VOICE).audio, dtype=np.float32)
        out = a.out or "local.wav"
        with wave.open(out, "wb") as w:
            w.setnchannels(1), w.setsampwidth(2), w.setframerate(24000)
            w.writeframes((np.clip(audio, -1, 1) * 32767).round().astype("<i2").tobytes())
        print(f"wrote {out}: {len(audio) / 24000:.2f} s")
        return 0

    sents = sentences(a.text)
    body = ";".join(",".join(map(str, s)) for s in sents)
    if a.ids:
        print(body)
        return 0
    url = f"http://{a.host}/say" + ("?quiet=1" if a.quiet else "")
    req = urllib.request.Request(url, data=body.encode(), headers={"Content-Type": "text/plain"})
    try:
        with urllib.request.urlopen(req, timeout=120) as r:
            wav = r.read()
            ms, secs = r.headers.get("X-Synth-Ms"), r.headers.get("X-Audio-S")
    except urllib.error.HTTPError as e:
        print(f"the board said no ({e.code}): {e.read().decode().strip()}", file=sys.stderr)
        return 1
    print(f"{len(sents)} sentence(s), {sum(map(len, sents))} ids: {secs} s of speech worked out in {ms} ms")
    if a.out:
        Path(a.out).write_bytes(wav)
        print(f"wrote {a.out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())

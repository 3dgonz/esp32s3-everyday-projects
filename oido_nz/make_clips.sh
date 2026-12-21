#!/bin/bash
# Make 16 kHz mono WAV test clips from sentences.txt with two macOS voices (Karen, en_AU; Daniel, en_GB).
# These are synthetic voices, not real New Zealand speakers. Needs macOS `say` and ffmpeg.
# usage: ./make_clips.sh [out_dir]
set -e
OUT=${1:-nz_clips}; mkdir -p "$OUT"
i=0
while IFS= read -r s; do
  [ -z "$s" ] && continue
  for v in Karen Daniel; do
    n=$(printf "nz%02d_%s" $i $v)
    say -v $v -o "$OUT/$n.aiff" "$s"
    # 0.3 s of silence before and 0.6 s after, like someone pausing around a command
    ffmpeg -nostdin -loglevel error -y -i "$OUT/$n.aiff" -af "adelay=300,apad=pad_dur=0.6" -ac 1 -ar 16000 -sample_fmt s16 "$OUT/$n.wav"
    rm "$OUT/$n.aiff"
  done
  i=$((i+1))
done < "$(dirname "$0")/sentences.txt"
echo "wrote $(ls "$OUT"/*.wav | wc -l) clips to $OUT"

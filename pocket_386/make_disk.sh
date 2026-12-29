#!/bin/sh
# Builds main/../fs/pcdisk.img: a 1.44 MB FreeDOS 1.4 boot floppy with a few
# text-mode programs, from the official FreeDOS downloads (checked by SHA-256).
# Needs curl, unzip and mtools (brew install mtools / apt install mtools).
set -eu
cd "$(dirname "$0")"
WORK=build-disk
OUT=fs/pcdisk.img
mkdir -p "$WORK" fs
FD=https://www.ibiblio.org/pub/micro/pc-stuff/freedos/files
get() { # url sha256 file
  [ -f "$WORK/$3" ] || curl -fsSL "$1" -o "$WORK/$3"
  echo "$2  $WORK/$3" | shasum -a 256 -c - >/dev/null || { echo "checksum failed: $3"; exit 1; }
}
get $FD/distributions/1.4/FD14-FloppyEdition.zip 45b1fa7c52dd996c3bfa5e352ffcd410781b952a6ad629f15a4c9ec4bbaefc5a floppy.zip
while read -r pkg sum; do
  get "$FD/repositories/1.4/$pkg.zip" "$sum" "$(basename "$pkg").zip"
done < packages.txt

export MTOOLS_SKIP_CHECK=1
rm -rf "$WORK/x"; mkdir -p "$WORK/x"
unzip -oq "$WORK/floppy.zip" 144m/x86BOOT.img -d "$WORK"
cp "$WORK/144m/x86BOOT.img" "$OUT"
I="-i $OUT"
# drop the installer and the language files: this floppy boots straight to a prompt
mdeltree $I ::/FREEDOS/NLS ::/FREEDOS/CONFIGS
mdel $I ::/SETUP.BAT ::/FREEDOS/VERSION.FDI
for f in SLICEREX.EXE SETLANG.BAT WELCOME.BAT FASTHELP.BAT COUNTRY.SYS FDISK.EXE FDISK.INI; do
  mdel $I "::/FREEDOS/BIN/$f"
done
mmd $I ::/GAMES ::/BASIC
for z in edit find tree nansi; do
  unzip -oq "$WORK/$z.zip" 'BIN/*' -d "$WORK/x/$z"
  mcopy $I -o "$WORK/x/$z"/BIN/* ::/FREEDOS/BIN/
done
# each game in its own folder with its data files, started by a .BAT in \GAMES
game() { # zip folder files...
  z=$1; d=$2; shift 2
  unzip -oq "$WORK/$z.zip" -d "$WORK/x/$z"
  mmd $I "::/GAMES/$d"
  for f in "$@"; do mcopy $I -o "$WORK/x/$z/GAMES/$d/"$f "::/GAMES/$d/"; done
}
game eliza ELIZA ELIZA.EXE RESPONSE.DAT ELIZA.DOC
game vitetris VITETRIS TETRIS16.EXE LICENCE.TXT
for g in ELIZA:ELIZA TETRIS16:VITETRIS; do
  n=${g%%:*}; d=${g#*:}
  printf '@ECHO OFF\r\nCD \\GAMES\\%s\r\n%s.EXE %%1 %%2\r\nCD \\\r\n' "$d" "$n" > "$WORK/x/$n.BAT"
  mcopy $I -o "$WORK/x/$n.BAT" ::/GAMES/
done
unzip -oq "$WORK/bwbasic.zip" -d "$WORK/x/bwbasic"
mcopy $I -o "$WORK/x/bwbasic/DEVEL/BWBASIC/BWBASIC.EXE" "$WORK/x/bwbasic/DEVEL/BWBASIC/DOS4GW.EXE" ::/BASIC/
for f in FDCONFIG.SYS FDAUTO.BAT TRY.BAT HELLO.BAS; do
  # DOS line endings
  sed 's/$/\r/' "disk/$f" > "$WORK/x/$f"
  mcopy $I -o "$WORK/x/$f" ::/
done
mlabel $I ::POCKET386
mdir $I -w ::/

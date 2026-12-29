#!/bin/sh
# Gets the tiny386 emulator source (BSD-3-Clause) at the commit we tested, and
# the SeaBIOS / VGA BIOS images (LGPL-3.0) from tiny386's release page.
set -eu
cd "$(dirname "$0")"
COMMIT=10003c3
[ -d tiny386 ] || git clone -q https://github.com/hchunhui/tiny386 tiny386
git -C tiny386 checkout -q "$COMMIT"
mkdir -p fs build-bios
if [ ! -f fs/bios.bin ] || [ ! -f fs/vgabios.bin ]; then
  curl -fsSL https://github.com/hchunhui/tiny386/releases/download/continuous/tiny386.tar.xz -o build-bios/t.tar.xz
  tar -xJf build-bios/t.tar.xz -C build-bios tiny386/bios.bin tiny386/vgabios.bin
  cp build-bios/tiny386/bios.bin build-bios/tiny386/vgabios.bin fs/
fi
# the release is rebuilt on every push; these are the images we tested with
shasum -a 256 -c - <<SUMS || echo "Note: BIOS images differ from the ones we tested (tiny386 release was rebuilt). They should still work."
e7dc12d6fc8b73526bfbcb1181f2fdaef94561d0f2e2a878ca080041318935f9  fs/bios.bin
eb08c66cec4d3e4f46bd21f1a8f4b2cc236070651ec5f6f5d9df2fb18c3e422c  fs/vgabios.bin
SUMS

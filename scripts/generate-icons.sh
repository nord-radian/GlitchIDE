#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
images=()
for size in 16 20 24 32 40 48 64 128 256; do
    rsvg-convert -w "$size" -h "$size" packaging/linux/glitch-ide.svg > "$tmp/$size.png"
    images+=("$tmp/$size.png")
done
cp "$tmp/256.png" packaging/glitch-ide.png
magick "${images[@]}" packaging/windows/glitch-ide.ico

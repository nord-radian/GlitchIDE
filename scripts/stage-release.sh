#!/usr/bin/env bash
# Copy the same tested package bytes to the release directory and the Apache site.
set -euo pipefail
cd "$(dirname "$0")/.."
site=${1:-../site}
test -f "$site/glitch-ide.html"
version=$(sed -n "s/^ *version: '\([^']*\)'.*/\1/p" meson.build | head -n1)
test -n "$version"
linux=glitch-ide-$version-linux-x86_64
files=(Glitch-IDE-Setup-x86_64.exe "$linux.run" "$linux.tar.gz")
release=dist/release-$version
web=$site/downloads/glitch-ide/$version
for file in "${files[@]}"; do
    test -s "dist/$file"
    grep -Fq "downloads/glitch-ide/$version/$file" "$site/glitch-ide.html"
done
# Windows uses an unversioned installer name. Reject stale builds before staging.
if ! 7z x -so "dist/Glitch-IDE-Setup-x86_64.exe" README.md | grep -Fx "# Glitch IDE $version Alpha" >/dev/null; then
    echo "Проверьте версию Windows-установщика и наличие 7z. Ожидается $version Alpha." >&2
    exit 1
fi
(cd dist && sha256sum --check --strict "$linux.tar.gz.sha256")
mkdir -p "$release" "$web"
for file in "${files[@]}"; do cp "dist/$file" "$release/"; done
(cd "$release" && sha256sum "${files[@]}" > SHA256SUMS.txt)
for file in "${files[@]}" SHA256SUMS.txt; do cp "$release/$file" "$web/"; done
(cd "$web" && sha256sum --check SHA256SUMS.txt)

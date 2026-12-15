#!/usr/bin/env bash
# Windows x86_64 release build (cross-compiled with mingw-w64) + NSIS installer.
# Needs: meson, ninja, x86_64-w64-mingw32-g++, makensis, SDL3 mingw packages in third_party/mingw.
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"

CROSS="packaging/windows/cross.ini"
sdl=(third_party/mingw/SDL3-*/x86_64-w64-mingw32)
ttf=(third_party/mingw/SDL3_ttf-*/x86_64-w64-mingw32)
if [[ ${#sdl[@]} != 1 || ${#ttf[@]} != 1 || ! -d $sdl || ! -d $ttf ]]; then
    echo "Expected one SDL3 and one SDL3_ttf MinGW package in third_party/mingw" >&2
    exit 1
fi

VERSION=$(sed -n "s/^ *version: '\([^']*\)'.*/\1/p" meson.build | head -n1)
DIST=dist
W="$DIST/Glitch-IDE-windows-x86_64"

if [ ! -f build-win/build.ninja ]; then
    mkdir -p build-win
    printf "[properties]\npkg_config_libdir = '%s'\n" \
        "$ROOT/$sdl/lib/pkgconfig:$ROOT/$ttf/lib/pkgconfig:/usr/x86_64-w64-mingw32/lib/pkgconfig" > build-win/sdl.ini
    meson setup build-win --cross-file "$CROSS" --cross-file build-win/sdl.ini --buildtype=release
fi
meson compile -j 1 -C build-win glitch-ide


rm -rf "$W"
mkdir -p "$W"
cp build-win/glitch-ide.exe "$W/"
cp third_party/mingw/SDL3-*/x86_64-w64-mingw32/bin/SDL3.dll \
   third_party/mingw/SDL3_ttf-*/x86_64-w64-mingw32/bin/SDL3_ttf.dll "$W/"
# mingw runtime
cp /usr/x86_64-w64-mingw32/bin/libgcc_s_seh-1.dll \
   /usr/x86_64-w64-mingw32/bin/libstdc++-6.dll \
   /usr/x86_64-w64-mingw32/bin/libwinpthread-1.dll "$W/"
cp README.md packaging/glitch-ide.png packaging/windows/glitch-ide.ico "$W/"
cp -r packaging/notices "$W/"
cp third_party/mingw/SDL3-*/LICENSE.txt "$W/notices/SDL3.txt"
cp third_party/mingw/SDL3_ttf-*/LICENSE.txt "$W/notices/SDL3_ttf.txt"
cp /usr/share/licenses/mingw-w64-crt/COPYING*.txt "$W/notices/"
cp /usr/share/licenses/spdx/GPL-3.0-only.txt /usr/share/licenses/gcc/RUNTIME.LIBRARY.EXCEPTION "$W/notices/"

# Data dirs (find_repo() looks next to the exe)
cp -a targets templates tools fonts "$W/"

# Installer
cp packaging/windows/installer.nsi "$W/installer.nsi"
mkdir -p "$DIST"
(cd "$W" && makensis -V2 installer.nsi >/tmp/glitch-ide-nsis.log 2>&1) || { tail -40 /tmp/glitch-ide-nsis.log; exit 1; }

rm -rf "$W"
echo "готово: $DIST/Glitch-IDE-Setup-x86_64.exe"
ls -lh "$DIST/Glitch-IDE-Setup-x86_64.exe"

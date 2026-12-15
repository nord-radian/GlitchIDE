#!/usr/bin/env bash
# Переносимый архив для Linux x86_64: бинарник, данные, SDL3 и скрипт запуска.
# Не требует сети и appimagetool. Результат: dist/glitch-ide-<версия>-linux-<арх>.tar.gz
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"

VERSION=$(sed -n "s/^ *version: '\([^']*\)'.*/\1/p" meson.build | head -n1)
ARCH=$(uname -m)
NAME="glitch-ide-${VERSION}-linux-${ARCH}"
BUILD=build-release
DIST=dist
STAGE="$DIST/stage"
TREE="$DIST/$NAME"

if [ ! -f "$BUILD/build.ninja" ]; then
    meson setup "$BUILD" --buildtype=release --prefix=/usr
fi
ninja -j1 -C "$BUILD" glitch-ide

rm -rf "$STAGE" "$TREE"
meson install -C "$BUILD" --destdir "$(pwd)/$STAGE" --no-rebuild >/dev/null

mkdir -p "$TREE/bin" "$TREE/lib" "$TREE/share"
cp -a "$STAGE/usr/bin/glitch-ide" "$TREE/bin/"
cp -a "$STAGE/usr/share/glitch-ide" "$TREE/share/"
cp -a "$STAGE/usr/share/applications" "$STAGE/usr/share/icons" "$TREE/share/"

# SDL3 не входит в систему на всех дистрибутивах: кладём его рядом. glibc, libstdc++, freetype и harfbuzz — системные.
ldd "$TREE/bin/glitch-ide" | awk '/libSDL3/ {print $3}' | while read -r lib; do
    cp -L "$lib" "$TREE/lib/"
done

cat > "$TREE/glitch-ide.sh" <<'EOF'
#!/bin/sh
# Запуск Glitch IDE из распакованного архива.
HERE=$(dirname "$(readlink -f "$0")")
LD_LIBRARY_PATH="$HERE/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
export LD_LIBRARY_PATH
exec "$HERE/bin/glitch-ide" "$@"
EOF
chmod +x "$TREE/glitch-ide.sh"

# Проверка: архив запускает данные из своего каталога, без обращения к исходникам.
"$TREE/glitch-ide.sh" --check-targets >/dev/null

cp -r packaging/notices "$TREE/"
cp /usr/share/licenses/sdl3/LICENSE "$TREE/notices/SDL3.txt"
cp /usr/share/licenses/sdl3_ttf/LICENSE "$TREE/notices/SDL3_ttf.txt"
tar -C "$DIST" -czf "$DIST/$NAME.tar.gz" "$NAME"
(cd "$DIST" && sha256sum "$NAME.tar.gz" > "$NAME.tar.gz.sha256")
rm -rf "$STAGE"
echo "готово: $DIST/$NAME.tar.gz"
cat "$DIST/$NAME.tar.gz.sha256"

hash=$(cut -d' ' -f1 "$DIST/$NAME.tar.gz.sha256")
sed "s/@SHA256@/$hash/" packaging/linux/setup.sh > "$DIST/$NAME.run"
cat "$DIST/$NAME.tar.gz" >> "$DIST/$NAME.run"
chmod +x "$DIST/$NAME.run"

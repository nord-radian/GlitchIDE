#!/bin/sh
# The packaging script appends a tar.gz archive after the marker.
set -eu
if [ "$(id -u)" = 0 ]; then
    echo "Запустите установщик от обычного пользователя без sudo." >&2
    exit 1
fi
root="$HOME/.local/opt"
apps="$HOME/.local/share/applications"
mkdir -p "$root" "$apps"
tmp=$(mktemp -d "$root/.glitch-ide.XXXXXXXX")
trap 'rm -rf "$tmp"' EXIT
trap 'exit 1' INT TERM
line=$(awk '/^__ARCHIVE__$/ {print NR+1; exit}' "$0")
tail -n +"$line" "$0" > "$tmp/package"
[ "$(sha256sum < "$tmp/package" | cut -d' ' -f1)" = '@SHA256@' ] || {
    echo 'Установщик повреждён.' >&2
    exit 1
}
mkdir "$tmp/app"
tar -xzf "$tmp/package" --strip-components=1 -C "$tmp/app"
"$tmp/app/glitch-ide.sh" --check-targets >/dev/null
dest="$root/glitch-ide"
if [ -e "$dest" ] || [ -L "$dest" ]; then
    if [ -L "$dest" ] || [ ! -f "$dest/.installed-by-glitch" ]; then
        echo "Каталог уже занят: $dest" >&2
        exit 1
    fi
    backup=$(mktemp -d "$root/glitch-ide-backup.XXXXXXXX")
    mv "$dest" "$backup/app"
    echo "Предыдущая версия сохранена в $backup/app"
fi
touch "$tmp/app/.installed-by-glitch"
if ! mv "$tmp/app" "$dest"; then
    if [ -n "${backup:-}" ]; then mv "$backup/app" "$dest"; fi
    exit 1
fi
{
    grep -vE '^(Exec|Icon)=' "$dest/share/applications/glitch-ide.desktop"
    printf 'Exec="%s/glitch-ide.sh" %%F\n' "$dest"
    printf 'Icon=%s/share/icons/hicolor/scalable/apps/glitch-ide.svg\n' "$dest"
} > "$apps/glitch-ide.desktop"
echo "Glitch IDE установлена. Запуск из меню приложений или $dest/glitch-ide.sh"
exit 0
__ARCHIVE__

#!/usr/bin/env bash
# Единая проверка Glitch IDE: сборка, тесты, описания целей, установка, индекс целей и самотест ESP32.
# Все файлы этапов пишутся в /tmp/opencode/check-run/. Код выхода 1 — если любой этап не прошёл.
# Сеть не нужна: самотест ESP32 запускается только при уже загруженном SDK и тулчейне, иначе пропускается.
set -uo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
BUILD="$ROOT/build-dev"
RUN=/tmp/opencode/check-run
LOG="$RUN/logs"
SKIP=77
FAILED=()

rm -rf "$RUN"
mkdir -p "$LOG"

# step ИМЯ КОМАНДА...: код 0 — ок, SKIP — пропуск с причиной из вывода, иначе — ошибка с хвостом лога.
step() {
    local name=$1 log rc
    shift
    log="$LOG/$(echo "$name" | tr ' /' '__').log"
    printf '== %s\n' "$name"
    "$@" >"$log" 2>&1
    rc=$?
    if [ "$rc" -eq 0 ]; then
        echo "   ок"
    elif [ "$rc" -eq "$SKIP" ]; then
        echo "   ПРОПУЩЕН: $(tail -n1 "$log")"
    else
        FAILED+=("$name")
        echo "   ОШИБКА (код $rc), лог: $log"
        tail -n 12 "$log" | sed 's/^/   | /'
    fi
    return "$rc"
}

build_tree() {
    if [ ! -f "$BUILD/build.ninja" ]; then
        meson setup "$BUILD" "$ROOT" || return 1
    fi
    ninja -C "$BUILD"
}

run_test() {
    # Тесты ищут tests/fixtures относительно каталога сборки, как и meson test.
    (cd "$BUILD" && "$1")
}

check_targets() {
    "$BUILD/glitch-ide" --check-targets
}

install_tree() {
    rm -rf "$RUN/pkg"
    meson install -C "$BUILD" --destdir "$RUN/pkg" --no-rebuild || return 1
    local bin
    bin=$(installed_bin) || return 1
    [ ! -e "$(dirname "$bin")/core-test" ] || { echo "core-test попал в установку"; return 1; }
    [ -f "$(dirname "$bin")/../share/glitch-ide/targets/index.json" ] || { echo "нет данных targets/"; return 1; }
    [ -f "$(dirname "$bin")/../share/applications/glitch-ide.desktop" ] || { echo "нет glitch-ide.desktop"; return 1; }
}

installed_bin() {
    local found
    found=$(find "$RUN/pkg" -path '*/bin/glitch-ide' -type f)
    [ -n "$found" ] || { echo "glitch-ide не установлен в $RUN/pkg"; return 1; }
    echo "$found"
}

installed_targets_match() {
    local bin
    bin=$(installed_bin) || return 1
    "$bin" --check-targets >"$RUN/check-targets-installed.txt" 2>&1 || return 1
    "$BUILD/glitch-ide" --check-targets >"$RUN/check-targets-source.txt" 2>&1 || return 1
    diff "$RUN/check-targets-source.txt" "$RUN/check-targets-installed.txt"
}

installed_run() {
    local bin rc
    bin=$(installed_bin) || return 1
    SDL_VIDEO_DRIVER=offscreen timeout 5 "$bin" --data "$RUN/data-pkg"
    rc=$?
    # 124 — окно работало до таймаута, это нормально для GUI.
    [ "$rc" -eq 0 ] || [ "$rc" -eq 124 ]
}

build_index() {
    local bin dir
    bin=$(installed_bin) || return 1
    dir=$(dirname "$bin")/../share/glitch-ide
    # Индекс строится в установленной копии (в $RUN), исходники не трогаем.
    "$bin" --build-index || return 1
    diff "$ROOT/targets/index.json" "$dir/targets/index.json" || {
        echo "targets/index.json после --build-index отличается от исходного"
        return 1
    }
}

esp32_selftest() {
    local real="${XDG_DATA_HOME:-$HOME/.local/share}/GlitchIDE/glitch-ide"
    local sdk="$real/sdk/esp32" target="$ROOT/targets/xtensa-lx6/esp32.json"
    local commit recorded toolchain sub
    commit=$(sed -n 's/.*"commit": *"\([0-9a-f]*\)".*/\1/p' "$target" | head -n1)
    recorded=$(head -n1 "$sdk/commit.txt" 2>/dev/null)
    if [ ! -d "$sdk/repo/.git" ] || [ "$recorded" != "$commit" ]; then
        echo "SDK ESP32 не загружен в $sdk (нужен коммит $commit); загрузка по сети здесь не выполняется"
        return "$SKIP"
    fi
    # Тулчейн ищется как в tools::find: <данные>/tools/<имя>/<версия>/<платформа>/<entry>.
    local manifest="$ROOT/tools/manifest.json" name=xtensa-esp32-elf version platform entry
    version=$(grep -A4 "\"name\": \"$name\"" "$manifest" | sed -n 's/.*"version": "\([^"]*\)".*/\1/p' | head -n1)
    platform=$(grep -A4 "\"name\": \"$name\"" "$manifest" | sed -n 's/.*"platform": "\([^"]*\)".*/\1/p' | head -n1)
    entry=$(grep -A8 "\"name\": \"$name\"" "$manifest" | sed -n 's/.*"entry": "\([^"]*\)".*/\1/p' | head -n1)
    toolchain="$real/toolchains/$name"
    if [ -z "$version" ] || [ ! -x "$toolchain/$entry" ]; then
        echo "тулчейн $name не установлен в $toolchain (нет $entry)"
        return "$SKIP"
    fi
    for sub in $(sed -n '/"submodules"/,/]/p' "$target" | grep -o '"[^"]*/[^"]*"' | tr -d '"'); do
        if [ -z "$(ls -A "$sdk/repo/$sub" 2>/dev/null)" ]; then
            echo "подмодуль $sub не загружен; без сети самотест не запускается"
            return "$SKIP"
        fi
    done

    # Изолированные данные в $RUN: SDK и тулчейн подключаются симлинками на уже загруженные копии.
    local data="$RUN/esp32/data"
    mkdir -p "$data/sdk" "$data/tools/$name/$version" "$RUN/esp32/shots" "$RUN/esp32/work"
    ln -s "$sdk" "$data/sdk/esp32"
    ln -s "$toolchain" "$data/tools/$name/$version/$platform"
    SDL_VIDEO_DRIVER=offscreen timeout 900 "$BUILD/glitch-ide" --selftest --target esp32 \
        --data "$data" --shots "$RUN/esp32/shots" --work "$RUN/esp32/work"
}

step "сборка (ninja -C build-dev)" build_tree || { echo "ИТОГ: сборка не прошла"; exit 1; }
step "core-test" run_test "$BUILD/core-test"
step "editor-test" run_test "$BUILD/editor-test"
step "проверка целей (--check-targets)" check_targets
step "установка в $RUN/pkg" install_tree
step "установленная копия: цели совпадают с исходниками" installed_targets_match
step "установленная копия: запуск (offscreen, 5 с)" installed_run
step "--build-index: индекс не изменился" build_index
step "самотест ESP32" esp32_selftest

if [ "${#FAILED[@]}" -eq 0 ]; then
    echo "ИТОГ: все этапы пройдены (логи: $LOG)"
    exit 0
fi
echo "ИТОГ: ошибки в этапах: $(IFS=', '; echo "${FAILED[*]}")"
exit 1

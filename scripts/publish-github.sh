#!/usr/bin/env bash
# Publish the exact source tag and staged binaries, or verify them offline.
set -euo pipefail
cd "$(dirname "$0")/.."
repo=nord-radian/GlitchIDE
case "$*" in
    --check|--publish) ;;
    *) echo "Использование: $0 --check | --publish" >&2; exit 2 ;;
esac
test "$(git remote get-url --push origin)" = "git@github.com:$repo.git"
version=$(git show refs/heads/main:meson.build | sed -n "s/^ *version: '\([^']*\)'.*/\1/p")
[[ $version =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]]
tag=v$version-alpha
main=$(git rev-parse refs/heads/main)
releases=$(git rev-parse refs/heads/releases)
tag_obj=$(git rev-parse "refs/tags/$tag")
test "$(git rev-parse "refs/tags/$tag^{commit}")" = "$main" || {
    echo "Вершина main не совпадает с $tag" >&2
    exit 1
}
stage=dist/release-$version
linux=glitch-ide-$version-linux-x86_64
assets=()
for file in Glitch-IDE-Setup-x86_64.exe "$linux.run" "$linux.tar.gz" SHA256SUMS.txt; do
    git show "$releases:$version/$file" | cmp - "$stage/$file"
    assets+=("$stage/$file")
done
(cd "$stage" && sha256sum --check --strict SHA256SUMS.txt)
git show "$main:CHANGELOG.md" | cmp - CHANGELOG.md
echo "Glitch IDE $version Alpha · main $main · releases $releases"
if [[ $1 == --check ]]; then exit 0; fi

gh auth status --hostname github.com >/dev/null 2>&1 || gh auth login --hostname github.com --web --git-protocol ssh
test "$(gh api user --jq .login)" = nord-radian || { echo "Выберите в gh учётную запись nord-radian" >&2; exit 1; }
gh repo view "$repo" --json name >/dev/null
git push --atomic origin "$main:refs/heads/main" "$releases:refs/heads/releases" "$tag_obj:refs/tags/$tag"
if gh release view "$tag" -R "$repo" --json url --jq .url 2>/dev/null; then
    echo "Релиз уже существует. Проверьте вложения, файлы не заменены."
    exit 0
fi
gh release create "$tag" -R "$repo" --verify-tag --prerelease --title "Glitch IDE $version Alpha" \
    --notes-file CHANGELOG.md "${assets[@]}"

#!/bin/sh
set -eu

repo_root=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
web="$repo_root/apps/web"

for required in \
    package.json package-lock.json index.html vite.config.js \
    config/local.example.json src/client/App.jsx src/client/selectionModel.js \
    src/client/videoFilters.js src/server/app.mjs src/server/playback.mjs \
    tests/api.test.mjs tests/selectionModel.test.mjs; do
    test -f "$web/$required"
done

for forbidden in .git .worktrees .superpowers .cache data logs config/local.json; do
    test ! -e "$web/$forbidden"
done

test -z "$(find "$web" -name .DS_Store -print -quit)"

find "$web" -type d \( -name node_modules -o -name dist \) -print |
while IFS= read -r generated; do
    generated=${generated#"$repo_root/"}
    git -C "$repo_root" check-ignore -q --no-index -- "$generated"
    test -z "$(git -C "$repo_root" ls-files -- "$generated")"
done

grep -F -- 'createBatchMoveHandler' "$web/src/server/app.mjs" >/dev/null
grep -F -- 'createBatchTrashHandler' "$web/src/server/app.mjs" >/dev/null
grep -F -- 'buildRecursiveSearchScope' "$web/src/client/videoFilters.js" >/dev/null
grep -F -- 'toggleSelection' "$web/src/client/selectionModel.js" >/dev/null

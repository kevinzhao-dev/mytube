#!/bin/sh
set -eu

repo_root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
temp_root=$(mktemp -d "${TMPDIR:-/tmp}/mytube-components.XXXXXX")
TMPDIR=$temp_root
export TMPDIR

cleanup() {
    status=$?
    trap - 0 1 2 15
    rm -rf "$temp_root"
    exit "$status"
}
trap cleanup 0
trap 'exit 129' 1
trap 'exit 130' 2
trap 'exit 143' 15

"$repo_root/tests/dependency-reduction/no_legacy_python_test.sh"
"$repo_root/tests/components/player_component_test.sh"
"$repo_root/tests/components/browser_component_test.sh"
"$repo_root/tests/components/translator_component_test.sh"

cd "$repo_root"
env GOCACHE="$temp_root/gocache" GOPATH="$temp_root/gopath" go test ./...
env GOCACHE="$temp_root/gocache" GOPATH="$temp_root/gopath" \
    go build -o "$temp_root/mytube" ./cmd/mytube
"$temp_root/mytube" --help >/dev/null

cd "$repo_root/components/player"
env GOCACHE="$temp_root/gocache" GOPATH="$temp_root/gopath" go test ./...
env GOCACHE="$temp_root/gocache" GOPATH="$temp_root/gopath" \
    go build -o "$temp_root/pp" ./cmd/pp
"$temp_root/pp" --help >/dev/null

cd "$repo_root/apps/web"
test -d node_modules || {
    echo 'apps/web/node_modules is missing; run npm ci in apps/web' >&2
    exit 1
}
npm test
npm run build -- --outDir "$temp_root/browser-dist" --emptyOutDir

cd "$repo_root"

cmake -S "$repo_root/components/translator" \
      -B "$temp_root/translator-build" \
      -DCMAKE_BUILD_TYPE=Release
cmake --build "$temp_root/translator-build" -j 4
ctest --test-dir "$temp_root/translator-build" --output-on-failure
test "$(ctest --test-dir "$temp_root/translator-build" -N |
    awk '/Total Tests:/ {print $3}')" = 16

"$repo_root/tests/components/browser_component_test.sh"
"$repo_root/tests/components/translator_component_test.sh"

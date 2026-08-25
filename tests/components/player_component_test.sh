#!/bin/sh
set -eu

repo_root=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
player="$repo_root/components/player"

for required in \
    Makefile README.md go.mod cmd/pp/main.go \
    internal/mpv/ipc.go internal/mpv/proc.go \
    internal/pp/app.go internal/pp/mpv_files.go \
    internal/pp/playlist.go internal/pp/timestamps.go \
    internal/tty/keys.go internal/tty/avail_darwin.go; do
    test -f "$player/$required"
done

for forbidden in .git .claude bin .gocache .gopath .DS_Store; do
    test ! -e "$player/$forbidden"
done

grep -F -- 'keyboard-first video player CLI' "$player/README.md" >/dev/null
grep -F -- 'module video-player' "$player/go.mod" >/dev/null

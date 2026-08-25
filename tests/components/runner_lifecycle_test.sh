#!/bin/sh
set -eu

repo_root=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
test_root=$(mktemp -d "${TMPDIR:-/tmp}/mytube-runner-lifecycle.XXXXXX")
runner_pid=
browser_artifact="$repo_root/apps/web/src/.DS_Store"
translator_artifact="$repo_root/components/translator/src/__pycache__"

cleanup() {
    cleanup_status=$?
    trap - 0 1 2 15
    if test -n "$runner_pid"; then
        kill "$runner_pid" 2>/dev/null || true
        wait "$runner_pid" 2>/dev/null || true
    fi
    if test -f "$test_root/browser-artifact-created"; then
        rm -f "$browser_artifact"
    fi
    if test -f "$test_root/translator-artifact-created"; then
        rm -rf "$translator_artifact"
    fi
    rm -rf "$test_root"
    exit "$cleanup_status"
}
trap cleanup 0
trap 'exit 129' 1
trap 'exit 130' 2
trap 'exit 143' 15

test ! -e "$browser_artifact"
test ! -e "$translator_artifact"

shim_dir="$test_root/bin"
mkdir -p "$shim_dir"

cat >"$shim_dir/go" <<'EOF'
#!/bin/sh
set -eu

printf '%s\n' "${TMPDIR:?}" >"$TEST_STATE/runner-tmp"
mkdir -p "$TMPDIR/go-fixture"

count=0
test ! -f "$TEST_STATE/go-count" || count=$(cat "$TEST_STATE/go-count")
count=$((count + 1))
printf '%s\n' "$count" >"$TEST_STATE/go-count"

if test "$RUNNER_TEST_MODE" = signal && test "$count" -eq 1; then
    : >"$TEST_STATE/ready"
    sleep 2
elif test "$RUNNER_TEST_MODE" = signal; then
    : >"$TEST_STATE/continued-after-signal"
fi

output=
while test "$#" -gt 0; do
    if test "$1" = -o; then
        shift
        output=$1
        break
    fi
    shift
done

if test -n "$output"; then
    printf '%s\n' '#!/bin/sh' 'exit 0' >"$output"
    chmod +x "$output"
fi
EOF

cat >"$shim_dir/npm" <<'EOF'
#!/bin/sh
set -eu
mkdir -p "${TMPDIR:?}/npm-fixture"
if test "$RUNNER_TEST_MODE" = browser-pollution; then
    : >"$RUNNER_TEST_ROOT/browser-artifact-created"
    : >"$REPO_ROOT/apps/web/src/.DS_Store"
fi
EOF

cat >"$shim_dir/cmake" <<'EOF'
#!/bin/sh
set -eu
mkdir -p "${TMPDIR:?}/cmake-fixture"
EOF

cat >"$shim_dir/ctest" <<'EOF'
#!/bin/sh
set -eu
mkdir -p "${TMPDIR:?}/ctest-fixture"
for argument in "$@"; do
    if test "$argument" = -N; then
        : >"$TEST_STATE/count-query"
        printf '%s\n' 'Total Tests: 16'
    fi
done
if test "$RUNNER_TEST_MODE" = translator-pollution; then
    : >"$RUNNER_TEST_ROOT/translator-artifact-created"
    mkdir -p "$REPO_ROOT/components/translator/src/__pycache__"
    : >"$REPO_ROOT/components/translator/src/__pycache__/fixture.pyc"
fi
EOF

chmod +x "$shim_dir/go" "$shim_dir/npm" "$shim_dir/cmake" "$shim_dir/ctest"

run_runner() {
    mode=$1
    state="$test_root/state-$mode"
    inherited_tmp="$test_root/inherited-$mode"
    mkdir -p "$state" "$inherited_tmp"
    TMPDIR="$inherited_tmp" TEST_STATE="$state" RUNNER_TEST_MODE="$mode" \
        RUNNER_TEST_ROOT="$test_root" REPO_ROOT="$repo_root" \
        PATH="$shim_dir:$PATH" "$repo_root/scripts/test-components.sh"
}

test_lifecycle() {
    run_runner lifecycle
    runner_tmp=$(cat "$test_root/state-lifecycle/runner-tmp")
    test ! -e "$runner_tmp"
    test -f "$test_root/state-lifecycle/count-query"
}

test_signal() {
    mode=signal
    state="$test_root/state-$mode"
    inherited_tmp="$test_root/inherited-$mode"
    mkdir -p "$state" "$inherited_tmp"
    TMPDIR="$inherited_tmp" TEST_STATE="$state" RUNNER_TEST_MODE="$mode" \
        RUNNER_TEST_ROOT="$test_root" REPO_ROOT="$repo_root" \
        PATH="$shim_dir:$PATH" \
        "$repo_root/scripts/test-components.sh" &
    runner_pid=$!

    attempt=0
    while test ! -f "$state/ready"; do
        attempt=$((attempt + 1))
        test "$attempt" -lt 10
        sleep 1
    done

    signal_tmp=$(cat "$state/runner-tmp")
    kill -TERM "$runner_pid"
    set +e
    wait "$runner_pid"
    signal_status=$?
    set -e
    runner_pid=

    test "$signal_status" -eq 143
    test ! -e "$signal_tmp"
    test ! -e "$state/continued-after-signal"
}

test_pollution() {
    mode=$1
    set +e
    run_runner "$mode"
    status=$?
    set -e
    if test "$mode" = browser-pollution; then
        test -f "$test_root/browser-artifact-created"
        test "$status" -ne 0
        rm -f "$browser_artifact"
        rm -f "$test_root/browser-artifact-created"
    else
        test -f "$test_root/translator-artifact-created"
        test "$status" -ne 0
        rm -rf "$translator_artifact"
        rm -f "$test_root/translator-artifact-created"
    fi
}

case ${1:-all} in
    lifecycle) test_lifecycle ;;
    signal) test_signal ;;
    browser-pollution) test_pollution browser-pollution ;;
    translator-pollution) test_pollution translator-pollution ;;
    all)
        test_lifecycle
        test_signal
        test_pollution browser-pollution
        test_pollution translator-pollution
        ;;
    *)
        echo "usage: $0 [lifecycle|signal|browser-pollution|translator-pollution|all]" >&2
        exit 2
        ;;
esac

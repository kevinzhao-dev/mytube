#!/usr/bin/env bash
set -euo pipefail

test_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
source "${test_dir}/test_helpers.sh"

test_root="$(make_test_root)"
trap 'rm -rf -- "${test_root}"' EXIT
fixture="${test_root}/fixture repo"
fake_bin="${test_root}/fake-bin"
tool_log="${test_root}/tools.log"
mkdir -p "${fixture}/scripts" "${fixture}/tests/components" \
    "${fixture}/tests/dependency-reduction" "${fixture}/components/player" \
    "${fixture}/components/translator" "${fixture}/apps/web/node_modules" \
    "${fixture}/cmd/mytube" "${fake_bin}"
printf 'module fixture\n\ngo 1.22\n' >"${fixture}/go.mod"
printf 'package main\n\nfunc main() {}\n' >"${fixture}/cmd/mytube/main.go"
cp "${REPO_ROOT}/scripts/test-components.sh" "${fixture}/scripts/test-components.sh"
chmod +x "${fixture}/scripts/test-components.sh"
: >"${tool_log}"

for check in \
    tests/dependency-reduction/no_legacy_python_test.sh \
    tests/components/player_component_test.sh \
    tests/components/browser_component_test.sh \
    tests/components/translator_component_test.sh; do
    write_executable "${fixture}/${check}" '#!/bin/sh' 'exit 0'
done

for tool in awk basename chmod dirname env mkdir mktemp rm; do
    ln -s "$(command -v "${tool}")" "${fake_bin}/${tool}"
done
ln -s "$(command -v bash)" "${fake_bin}/bash"

write_executable "${fake_bin}/go" \
    '#!/usr/bin/env bash' \
    'printf "%s|go|%s\n" "$PWD" "$*" >>"${FAKE_TOOL_LOG:?}"' \
    'if [[ "${1:-}" == build ]]; then' \
    '  output=""; target=""; previous=""' \
    '  for argument in "$@"; do if [[ "$previous" == -o ]]; then output="$argument"; else target="$argument"; fi; previous="$argument"; done' \
    '  case "$PWD" in' \
    '    */components/player) [[ "$target" == ./cmd/pp && "$output" == */pp ]] || exit 1 ;;' \
    '    *) [[ "$target" == ./cmd/mytube && "$output" == */mytube ]] || exit 1 ;;' \
    '  esac' \
    '  if [[ "$output" == */mytube ]]; then' \
    '    printf "%s\n" "#!/usr/bin/env bash" "printf \"mytube|%s\\n\" \"\$*\" >>\"\$FAKE_TOOL_LOG\"" >"$output"' \
    '  else' \
    '    printf "#!/bin/sh\nexit 0\n" >"$output"' \
    '  fi' \
    '  chmod +x "$output"' \
    'fi'

write_executable "${fake_bin}/npm" \
    '#!/usr/bin/env bash' \
    'printf "%s|npm|%s\n" "$PWD" "$*" >>"${FAKE_TOOL_LOG:?}"' \
    'if [[ "${1:-}" == run && "${2:-}" == build ]]; then' \
    '  out_dir="$PWD/dist"; previous=""' \
    '  for argument in "$@"; do if [[ "$previous" == --outDir ]]; then out_dir="$argument"; fi; previous="$argument"; done' \
    '  mkdir -p "$out_dir/assets"; printf "<html></html>\n" >"$out_dir/index.html"' \
    'fi'

write_executable "${fake_bin}/cmake" \
    '#!/usr/bin/env bash' \
    'printf "%s|cmake|%s\n" "$PWD" "$*" >>"${FAKE_TOOL_LOG:?}"' \
    'previous=""' \
    'for argument in "$@"; do if [[ "$previous" == -B ]]; then mkdir -p "$argument"; fi; previous="$argument"; done'

write_executable "${fake_bin}/ctest" \
    '#!/usr/bin/env bash' \
    'printf "%s|ctest|%s\n" "$PWD" "$*" >>"${FAKE_TOOL_LOG:?}"' \
    'for argument in "$@"; do if [[ "$argument" == -N ]]; then printf "Total Tests: 16\n"; fi; done'

TMPDIR="${test_root}" PATH="${fake_bin}" FAKE_TOOL_LOG="${tool_log}" \
    "${fixture}/scripts/test-components.sh" >"${test_root}/output.txt" 2>&1

assert_absent "${fixture}/apps/web/dist"
assert_absent "${fixture}/mytube"
assert_absent "${fixture}/gocache"
assert_absent "${fixture}/gopath"
assert_contains "${tool_log}" "${fixture}|go|test ./..."
root_build_line="$(grep -F -- "${fixture}|go|build -o " "${tool_log}")"
case "${root_build_line}" in
    "${fixture}|go|build -o ${test_root}/mytube-components."*/mytube" ./cmd/mytube") ;;
    *) fail "component suite did not build root mytube into its temporary directory: ${root_build_line}" ;;
esac
assert_contains "${tool_log}" 'mytube|--help'
assert_contains "${tool_log}" "${fixture}/apps/web|npm|test"
assert_contains "${tool_log}" "${fixture}/apps/web|npm|run build"

printf 'PASS: component Browser build is isolated from the repository\n'

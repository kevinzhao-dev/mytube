#!/usr/bin/env bash
set -euo pipefail

test_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
source "${test_dir}/test_helpers.sh"

test_root="$(make_test_root)"
trap 'rm -rf -- "${test_root}"' EXIT
fake_home="${test_root}/home"
data_home="${test_root}/portable data"
fake_bin="${test_root}/bin"
stdout_file="${test_root}/stdout.json"
stderr_file="${test_root}/stderr.txt"

mkdir -p "${fake_home}" "${data_home}" "${fake_bin}"
for tool in video-translator ffmpeg curl whisper-cli llama-server; do
    write_executable "${fake_bin}/${tool}" '#!/usr/bin/env bash' 'exit 0'
done

if HOME="${fake_home}" XDG_DATA_HOME="${data_home}" \
    PATH="${fake_bin}:/usr/bin:/bin" \
    VIDEO_TRANSLATOR_BIN="${fake_bin}/video-translator" \
    "${REPO_ROOT}/components/translator/scripts/run.sh" \
    preflight --json --plain >"${stdout_file}" 2>"${stderr_file}"; then
    fail 'preflight without model files should fail'
fi

assert_contains "${stdout_file}" "\"path\":\"${data_home}/mytube/models/ggml-large-v3-turbo.bin\""
assert_contains "${stdout_file}" "\"path\":\"${data_home}/mytube/models/Qwen3.8-27B-UD-Q5_K_M.gguf\""
for dependency in ffmpeg curl whisper_cli llama_server; do
    if grep -F "\"name\":\"${dependency}\"" "${stdout_file}" >/dev/null; then
        fail "PATH dependency ${dependency} was not resolved"
    fi
done
if grep -F 'Workspace' "${stdout_file}" "${stderr_file}" >/dev/null; then
    fail 'runtime defaults still contain a developer Workspace path'
fi

printf 'PASS: portable translator runtime defaults\n'

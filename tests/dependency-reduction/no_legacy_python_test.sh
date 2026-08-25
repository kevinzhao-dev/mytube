#!/bin/sh
set -eu

repo_root=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
translator="$repo_root/components/translator"

for removed in \
    scripts/hf-kotoba-asr.py \
    tests/test_hf_kotoba_asr_script.py \
    tests/test_run_web_ui_script.cpp \
    tests/test_webui_server.py \
    tests/test_webui_static.py \
    webui; do
    test ! -e "$translator/$removed"
done

if grep -E -i 'kotoba|hugging[ -]?face|hf[-_ ]asr' \
    "$translator/CMakeLists.txt" \
    "$translator/README.md" \
    "$translator/scripts/run.sh" \
    "$translator/src/"*.cpp \
    "$translator/src/"*.h; then
    echo 'active translator implementation still advertises removed ASR support' >&2
    exit 1
fi

if grep -E -i 'find_package\(Python3|test_webui|test_hf_kotoba|run_web_mode|WEBUI_' \
    "$translator/CMakeLists.txt" "$translator/scripts/run.sh"; then
    echo 'active translator still contains a Python Web UI entry point' >&2
    exit 1
fi

python_files=$(find "$translator" \
    -path "$translator/build" -prune -o \
    -type f -name '*.py' -print)
test -z "$python_files"

grep -F -- 'test_removed_hf_asr_inputs_are_rejected' \
    "$translator/tests/test_cli_args.cpp" >/dev/null
grep -F -- 'test_removed_kotoba_inputs_are_rejected' \
    "$translator/tests/test_run_local_pipeline_script.cpp" >/dev/null
grep -F -- 'test_removed_web_command_is_rejected' \
    "$translator/tests/test_run_local_pipeline_script.cpp" >/dev/null
grep -F -- 'Open WebUI' \
    "$translator/tests/test_run_local_pipeline_script.cpp" >/dev/null
grep -F -- 'AsrBackend::WhisperCpp' \
    "$translator/src/pipeline.h" >/dev/null

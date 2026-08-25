#!/bin/sh
set -eu

repo_root=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
translator="$repo_root/components/translator"

for required in \
    CMakeLists.txt README.md scripts/run.sh \
    src/main.cpp src/pipeline.cpp src/queue_db.cpp \
    tests/test_pipeline_fixture.cpp tests/test_run_local_pipeline_script.cpp; do
    test -f "$translator/$required"
done

for removed in \
    scripts/hf-kotoba-asr.py \
    tests/test_hf_kotoba_asr_script.py \
    tests/test_run_web_ui_script.cpp \
    tests/test_webui_server.py \
    tests/test_webui_static.py \
    webui; do
    test ! -e "$translator/$removed"
done

for forbidden in .git snapshots scripts/snapshots; do
    test ! -e "$translator/$forbidden"
done

for forbidden_pattern in .DS_Store __pycache__ '*.pyc' '.venv*' .uv-python; do
    test -z "$(find "$translator" -name "$forbidden_pattern" -print -quit)"
done

find "$translator" -type d -name build -print |
while IFS= read -r generated; do
    generated=${generated#"$repo_root/"}
    git -C "$repo_root" check-ignore -q --no-index -- "$generated"
    test -z "$(git -C "$repo_root" ls-files -- "$generated")"
done

grep -F -- 'SKIPPED_NO_AUDIO=0' "$translator/scripts/run.sh" >/dev/null
grep -F -- 'models_url()' "$translator/scripts/run.sh" >/dev/null
grep -F -- 'test_directory_run_skips_video_without_audio' "$translator/tests/test_run_local_pipeline_script.cpp" >/dev/null
grep -F -- 'test_health_endpoint_alone_does_not_reuse_non_llamacpp_server' "$translator/tests/test_run_local_pipeline_script.cpp" >/dev/null
grep -F -- 'AsrBackend::WhisperCpp' "$translator/src/pipeline.h" >/dev/null
grep -F -- 'Open WebUI' \
    "$translator/tests/test_run_local_pipeline_script.cpp" >/dev/null

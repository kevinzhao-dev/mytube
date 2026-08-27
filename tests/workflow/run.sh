#!/usr/bin/env bash
set -euo pipefail

test_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

for test_file in \
    ../../scripts/check-repository-hygiene.sh \
    repository_hygiene_policy_test.sh \
    makefile_contract_test.sh \
    bootstrap_test.sh \
    runtime_defaults_test.sh \
    artifacts_test.sh \
    browser_runtime_test.sh \
    install_test.sh \
    clean_test.sh \
    component_isolation_test.sh \
    test_orchestration_test.sh; do
    bash "${test_dir}/${test_file}"
done

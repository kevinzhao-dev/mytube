#!/usr/bin/env bash
set -euo pipefail

test_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
repo_root="$(cd "${test_dir}/../.." && pwd)"
checker="${repo_root}/scripts/check-repository-hygiene.sh"
tmp_root="$(mktemp -d "${TMPDIR:-/tmp}/mytube-hygiene-policy.XXXXXX")"
trap 'rm -rf "${tmp_root}"' EXIT

failures=0

record_failure() {
    printf 'FAIL: %s\n' "$*" >&2
    failures=$((failures + 1))
}

initialize_fixture() {
    fixture_root="$1"
    mkdir -p "${fixture_root}/scripts"
    cp "${checker}" "${fixture_root}/scripts/check-repository-hygiene.sh"
    chmod +x "${fixture_root}/scripts/check-repository-hygiene.sh"
    printf '# fixture\n' >"${fixture_root}/README.md"
    printf '# fixture\n' >"${fixture_root}/CONTRIBUTING.md"
    printf 'fixture license\n' >"${fixture_root}/LICENSE"
    printf '.env\n.env.*\n!.env.example\n.superpowers/\n**/docs/superpowers/\n' \
        >"${fixture_root}/.gitignore"
    git -C "${fixture_root}" init -q
    git -C "${fixture_root}" add README.md CONTRIBUTING.md LICENSE .gitignore \
        scripts/check-repository-hygiene.sh
}

install_git_shim() {
    fixture_root="$1"
    mkdir -p "${fixture_root}/shim-bin"
    printf '%s\n' \
        '#!/usr/bin/env bash' \
        'set -euo pipefail' \
        'case "${MYTUBE_FAIL_GIT_OP:-}:${1:-}:$#" in' \
        '    grep:grep:*)' \
        '        printf "controlled git grep failure\\n" >&2' \
        '        exit 2' \
        '        ;;' \
        '    bare-ls-files:ls-files:1)' \
        '        printf "controlled git ls-files failure\\n" >&2' \
        '        exit 2' \
        '        ;;' \
        'esac' \
        'exec "${MYTUBE_REAL_GIT:?}" "$@"' \
        >"${fixture_root}/shim-bin/git"
    chmod +x "${fixture_root}/shim-bin/git"
}

assert_git_failure_is_rejected() {
    fixture_root="$1"
    failed_operation="$2"
    description="$3"
    real_git="$(command -v git)"
    install_git_shim "${fixture_root}"

    if git_failure_output="$(
        env PATH="${fixture_root}/shim-bin:${PATH}" \
            MYTUBE_REAL_GIT="${real_git}" \
            MYTUBE_FAIL_GIT_OP="${failed_operation}" \
            bash "${fixture_root}/scripts/check-repository-hygiene.sh" 2>&1
    )"; then
        git_failure_status=0
    else
        git_failure_status=$?
    fi

    git_failure_assertions_passed=true
    if [[ "${git_failure_status}" -eq 0 ]]; then
        record_failure "${description} was accepted"
        git_failure_assertions_passed=false
    fi
    if printf '%s\n' "${git_failure_output}" |
        grep -F 'PASS: community repository hygiene' >/dev/null; then
        record_failure "${description} printed the final PASS line"
        git_failure_assertions_passed=false
    fi

    if [[ "${git_failure_assertions_passed}" == true ]]; then
        printf 'PASS: %s is rejected without a final PASS line\n' "${description}"
    fi
}

mixed_root="${tmp_root}/mixed-paths"
initialize_fixture "${mixed_root}"
private_path="$(printf '/%s/%s/project' Users developer)"
printf 'allowed=/Users/example/project forbidden=%s\n' "${private_path}" >"${mixed_root}/paths.txt"
git -C "${mixed_root}" add paths.txt
if mixed_output="$(bash "${mixed_root}/scripts/check-repository-hygiene.sh" 2>&1)"; then
    record_failure 'mixed allowed and developer-specific paths were accepted'
elif ! printf '%s\n' "${mixed_output}" | grep -F 'developer-specific macOS path found' >/dev/null; then
    printf '%s\n' "${mixed_output}" >&2
    record_failure 'mixed paths failed for an unexpected reason'
else
    printf 'PASS: mixed path occurrences reject the developer-specific path\n'
fi

ignored_root="${tmp_root}/ignored-agent-state"
initialize_fixture "${ignored_root}"
mkdir -p "${ignored_root}/.superpowers"
printf 'local notes\n' >"${ignored_root}/.superpowers/notes.md"
if ignored_output="$(bash "${ignored_root}/scripts/check-repository-hygiene.sh" 2>&1)"; then
    printf 'PASS: ignored local agent state is allowed\n'
else
    printf '%s\n' "${ignored_output}" >&2
    record_failure 'ignored local agent state was rejected'
fi

for agent_docs_scope in root nested; do
    case "${agent_docs_scope}" in
        root) agent_docs_path='docs/superpowers/plan.md' ;;
        nested) agent_docs_path='components/player/docs/superpowers/plan.md' ;;
    esac
    ignored_docs_root="${tmp_root}/ignored-agent-docs-${agent_docs_scope}"
    initialize_fixture "${ignored_docs_root}"
    cp "${repo_root}/.gitignore" "${ignored_docs_root}/.gitignore"
    mkdir -p "${ignored_docs_root}/${agent_docs_path%/*}"
    printf 'agent plan\n' >"${ignored_docs_root}/${agent_docs_path}"
    if git -C "${ignored_docs_root}" add "${agent_docs_path}" 2>/dev/null; then
        record_failure "${agent_docs_scope} docs/superpowers documents were accepted by git add"
    elif ! git -C "${ignored_docs_root}" check-ignore -q "${agent_docs_path}"; then
        record_failure "${agent_docs_scope} docs/superpowers documents failed to add but are not ignored"
    else
        printf 'PASS: %s docs/superpowers agent documents are ignored\n' \
            "${agent_docs_scope}"
    fi
done

tracked_root="${tmp_root}/tracked-agent-state"
initialize_fixture "${tracked_root}"
mkdir -p "${tracked_root}/.superpowers"
printf 'tracked notes\n' >"${tracked_root}/.superpowers/notes.md"
git -C "${tracked_root}" add -f .superpowers/notes.md
if tracked_output="$(bash "${tracked_root}/scripts/check-repository-hygiene.sh" 2>&1)"; then
    record_failure 'tracked forbidden agent state was accepted'
elif ! printf '%s\n' "${tracked_output}" | grep -F 'internal artifact is tracked: .superpowers' >/dev/null; then
    printf '%s\n' "${tracked_output}" >&2
    record_failure 'tracked forbidden agent state failed for an unexpected reason'
else
    printf 'PASS: tracked forbidden agent state is rejected\n'
fi

for agent_docs_scope in root nested; do
    case "${agent_docs_scope}" in
        root) agent_docs_path='docs/superpowers/plan.md' ;;
        nested) agent_docs_path='components/player/docs/superpowers/plan.md' ;;
    esac
    tracked_docs_root="${tmp_root}/tracked-agent-docs-${agent_docs_scope}"
    initialize_fixture "${tracked_docs_root}"
    mkdir -p "${tracked_docs_root}/${agent_docs_path%/*}"
    printf 'forced agent plan\n' >"${tracked_docs_root}/${agent_docs_path}"
    git -C "${tracked_docs_root}" add -f "${agent_docs_path}"
    if tracked_docs_output="$(
        bash "${tracked_docs_root}/scripts/check-repository-hygiene.sh" 2>&1
    )"; then
        record_failure "force-added ${agent_docs_scope} docs/superpowers documents were accepted"
    elif ! printf '%s\n' "${tracked_docs_output}" |
        grep -F 'internal artifact is tracked:' >/dev/null; then
        printf '%s\n' "${tracked_docs_output}" >&2
        record_failure "force-added ${agent_docs_scope} docs/superpowers documents failed for an unexpected reason"
    else
        printf 'PASS: force-added %s docs/superpowers agent documents are rejected\n' \
            "${agent_docs_scope}"
    fi
done

git_grep_failure_root="${tmp_root}/git-grep-failure"
initialize_fixture "${git_grep_failure_root}"
assert_git_failure_is_rejected \
    "${git_grep_failure_root}" grep 'git grep operational failure'

git_ls_files_failure_root="${tmp_root}/git-ls-files-failure"
initialize_fixture "${git_ls_files_failure_root}"
assert_git_failure_is_rejected \
    "${git_ls_files_failure_root}" bare-ls-files 'git ls-files operational failure'

[[ "${failures}" -eq 0 ]] || exit 1

printf 'PASS: repository hygiene policy regression coverage\n'

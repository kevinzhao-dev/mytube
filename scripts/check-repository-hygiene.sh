#!/usr/bin/env bash
set -euo pipefail

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "${repo_root}"

fail() {
    printf 'FAIL: %s\n' "$*" >&2
    exit 1
}

for required in README.md CONTRIBUTING.md LICENSE; do
    [[ -f "${required}" ]] || fail "missing community file: ${required}"
done

for forbidden in .superpowers docs/MIGRATION.md \
    ':(glob)**/docs/superpowers/**'; do
    if ! tracked_forbidden="$(git ls-files -- "${forbidden}")"; then
        fail "git ls-files failed while checking internal artifact: ${forbidden}"
    fi
    [[ -z "${tracked_forbidden}" ]] || fail "internal artifact is tracked: ${forbidden}"
done

user_path_grep_status=0
user_path_matches="$(git grep -I -n -o -E "/Users/[^/[:space:]\"']+" -- . \
    ':(exclude)scripts/check-repository-hygiene.sh')" || user_path_grep_status=$?
[[ "${user_path_grep_status}" -le 1 ]] || fail 'git grep failed while checking developer-specific paths'
unexpected_user_paths="$(printf '%s\n' "${user_path_matches}" |
    grep -Ev ':/Users/(example|me)$' || true)"
[[ -z "${unexpected_user_paths}" ]] || {
    printf '%s\n' "${unexpected_user_paths}" >&2
    fail 'developer-specific macOS path found'
}

provenance_grep_status=0
provenance_matches="$(git grep -I -n -E \
    'dirty[- ](tracked|working)|source repositor(y|ies)|migration provenance|snapshot provenance' \
    -- . ':(exclude)scripts/check-repository-hygiene.sh')" || provenance_grep_status=$?
case "${provenance_grep_status}" in
    0)
        printf '%s\n' "${provenance_matches}" >&2
        fail 'private migration provenance found'
        ;;
    1) ;;
    *) fail 'git grep failed while checking private migration provenance' ;;
esac

if ! tracked_files="$(git ls-files)"; then
    fail 'git ls-files failed while checking sensitive filenames'
fi
if printf '%s\n' "${tracked_files}" |
    grep -E '(^|/)(\.env($|\.)|\.npmrc$|\.netrc$|id_(rsa|ed25519)|.*\.(pem|key|p12|pfx|sqlite|sqlite3|db|cookie|session)|credentials?\.json|secrets?\.json|tokens?\.json|auth\.json|local\.json)$' |
    grep -Ev '(^|/)\.env\.example$'; then
    fail 'sensitive local filename is tracked'
fi

grep -Fx '.env' .gitignore >/dev/null || fail '.env is not ignored'
grep -Fx '.env.*' .gitignore >/dev/null || fail '.env variants are not ignored'
grep -Fx '!.env.example' .gitignore >/dev/null || fail '.env.example is not allowed'
grep -Fx '.superpowers/' .gitignore >/dev/null || fail '.superpowers work artifacts are not ignored'
grep -Fx '**/docs/superpowers/' .gitignore >/dev/null || \
    fail 'docs/superpowers agent documents are not ignored'

printf 'PASS: community repository hygiene\n'

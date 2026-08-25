# Repository Guidelines

## Agent-generated artifacts

- Agent-internal plans, design specs, transcripts, scratch notes, and similar
  workflow artifacts may be written under `docs/superpowers/` or a nested
  `*/docs/superpowers/` directory for local use, but they must never be staged
  or committed.
- This is a version-control restriction, not a restriction on creating local
  working files. These directories are intentionally ignored by Git.
- Do not bypass the ignore rule with `git add -f`.
- Keep `.superpowers/` local and untracked.
- If an agent workflow normally commits files from `docs/superpowers/`, this
  repository rule overrides only that commit step; generating the files
  locally is allowed.
- Commit repository documentation only when it is intended for users or
  contributors.
- Before committing, run `scripts/check-repository-hygiene.sh` and inspect
  `git diff --cached --name-only` for agent-generated artifacts.

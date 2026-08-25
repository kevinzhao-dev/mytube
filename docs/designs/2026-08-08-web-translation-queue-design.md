# Web Translation Queue Design

## Summary

Add translation controls and status tags to the MyTube Web UI. A user selects one or more videos with the existing card checkboxes and chooses `Translate` from the bulk action bar. The Web backend submits only eligible, untranslated MP4 files to the Translator's existing SQLite queue. A Web-owned supervisor starts llama.cpp and one queue worker for the first pending job, processes one video end to end at a time, and stops the processes it owns when the Web queue is empty.

A same-stem sibling subtitle is the source of truth for completed translation: `clip.mp4` is translated when `clip.srt` exists. Already translated videos are visible as `Translated` and are never submitted or overwritten.

## Goals

- Let users select multiple videos in the Web UI and submit them for translation in one action.
- Reuse the Translator's persistent SQLite queue, retry behavior, and checkpoint resume support.
- Process one selected video end to end at a time.
- Skip videos that already have a same-stem `.srt`.
- Show `Unsupported`, `Queued`, `Translating`, `Translated`, and `Failed` states in the video cards.
- Let translation continue when only the browser tab is closed.
- Pause translation when the Browser backend stops and resume automatically when it starts again.
- Start llama.cpp for the first actionable Web job and stop it after the Web-managed queue becomes idle.
- Preserve the current command-line defaults and environment-variable configuration rather than adding a settings page.

## Non-goals

- Translating formats other than MP4.
- Multiple concurrent translation workers.
- A persistent daemon or LaunchAgent that continues after the Browser backend exits.
- A Web settings page for model or executable paths.
- Job cancellation, reordering, percentages, or per-segment progress.
- Replacing the Translator queue with a JavaScript queue.
- Changing the generated subtitle naming convention.

## Existing Context

- The Browser scanner indexes several video formats but does not currently index subtitle presence.
- Browser move, rename, and trash operations already treat a same-stem `.srt` as a video companion.
- `components/translator/scripts/run.sh` scans directory inputs recursively and skips MP4 files with a same-stem `.srt`.
- The Translator already stores queue jobs in `$HOME/translate-output/_queue/queue.sqlite` by default.
- The queue supports `stage` and `whole` modes. Web submissions will use `whole` mode so a single worker completes all stages for one video before leasing the next video.
- Pipeline resume is enabled by default and validates reusable stage artifacts.
- The installed runtime contains `video-translator`, but the Browser runtime manifest does not expose it and does not install the Translator runner scripts.

## Approaches Considered

### 1. Extend the existing SQLite queue

The Web backend submits jobs to the existing Translator queue and owns a small process supervisor. Queue persistence, retry, and checkpoints remain in the Translator component.

This is the selected approach because it avoids a second queue implementation and naturally supports restart and resume.

### 2. Maintain a queue in the Web backend

The Web backend could invoke `run.sh` directly for each selected video and keep a JavaScript FIFO. This is initially simpler to connect, but restart persistence, deduplication, retry, and state reconciliation would duplicate existing Translator behavior.

### 3. Add an independent daemon

A LaunchAgent could own the worker and continue after the Browser exits. This adds installation, upgrade, logging, and lifecycle complexity and conflicts with the chosen pause-when-Web-stops behavior.

## Architecture

### Browser scanner

The scanner adds these translation fields to each indexed video:

- `translationEligible`: true only for `.mp4` files, case-insensitively.
- `hasSubtitle`: true when a same-stem sibling `.srt` is a regular file.

The scanner uses the same companion-path rule as move, rename, and trash operations. That rule should live in one focused server utility so scanning and file operations cannot drift.

### Translator machine interface

The Translator adds machine-readable queue operations rather than requiring the Web backend to parse terminal-oriented output:

- `queue-status --json` reports jobs and their current task state, input path, mode, worker, attempts, and error.
- A queue operation releases running tasks owned by a specific worker back to `queued` after that worker has stopped. This is used only for graceful shutdown; crash recovery still relies on lease expiry.
- A queue operation completes a job without running the pipeline when a same-stem `.srt` appears before execution. The job is successful with a skip disposition and does not enqueue another task.

Existing human-readable CLI output remains the default unless `--json` is requested.

### Translator queue runner

The installed Translator runner gains a non-interactive queue-drain mode. It:

1. Validates the configured Translator, ffmpeg, curl, Whisper, llama.cpp, and model paths.
2. Checks the configured llama.cpp health endpoint.
3. Reuses a healthy external llama.cpp server or starts one and records ownership of its PID.
4. Starts exactly one queue worker that leases `whole` tasks.
5. Processes actionable whole-mode jobs sequentially until none remain.
6. Stops only the worker and llama.cpp process it started.
7. On termination, stops its worker before releasing that worker's active lease.

The runner rechecks for a same-stem `.srt` immediately before executing a job. If found, it completes the job as skipped without invoking the media pipeline or overwriting the subtitle.

The runner also exposes a non-mutating JSON preflight mode. Web submissions run preflight before the first queue mutation so a missing model or executable cannot create a half-submitted batch.

### Web TranslationManager

A dedicated server module owns Web translation orchestration. It does not implement queue storage or read SQLite directly. Its responsibilities are:

- Validate submitted video IDs against the current Browser index.
- Enforce library-root containment and MP4 eligibility.
- Recheck same-stem `.srt` files.
- Run Translator preflight before submitting a batch.
- Submit eligible files as `whole` queue jobs.
- Reconcile the queue with one queue-runner child process.
- Poll the machine-readable queue status internally and publish state changes through the existing SSE broker.
- Stop owned children during Browser backend shutdown without deleting queue or checkpoint data.
- Restart the runner at Browser startup when actionable whole-mode jobs exist.

The existing Translator queue is shared with CLI usage. The Web-managed runner consumes actionable `whole` tasks. The UI maps jobs to paths in the active library and does not expose jobs for other libraries.

## Runtime and Installation

The runtime manifest schema is extended with absolute, validated paths for:

- the `video-translator` binary;
- the Translator runner script.

The install workflow packages the runner and its shell helper alongside the Translator binary. The Go Browser launcher passes the resolved paths to the Node backend as Browser-owned environment variables, just as it currently does for the Player.

Translation configuration continues to use the existing runner defaults and environment variables, including the workspace root, ffmpeg, curl, Whisper executable and model, llama.cpp server and model, endpoint, and translator model. The Web UI does not add configuration controls in this version.

## API and Events

### `POST /api/batch/translate`

Request:

```json
{
  "ids": ["video-id-1", "video-id-2"]
}
```

Behavior:

1. Normalize and deduplicate IDs.
2. Resolve every ID against the current index.
3. Reject missing IDs and paths outside the active library root.
4. Categorize resolved videos as eligible, already translated, unsupported, or already active in the queue.
5. If there are eligible videos, run preflight before submitting any of them.
6. Submit each eligible video as a whole-mode job and start or reconcile the queue runner.

Response:

```json
{
  "ok": true,
  "queued": ["video-id-1"],
  "skippedTranslated": ["video-id-2"],
  "skippedUnsupported": [],
  "skippedDuplicate": []
}
```

If queue submission fails after a successful preflight, the response reports the jobs already submitted and a per-item failure instead of claiming atomic rollback.

### Library state

Each returned video includes the scanner fields plus a derived `translationStatus`:

- `unsupported` when the file is not an MP4;
- `translated` when `hasSubtitle` is true, regardless of stale queue state;
- `queued` when an active queue job has not started;
- `translating` when the job is running;
- `failed` when the newest relevant queue job failed;
- `null` when the video is eligible and has no job or subtitle.

Filesystem state wins over queue state so a completed `.srt` cannot remain visually stuck in `Translating`.

### SSE

The existing `/api/events` stream gains translation events:

- `translation:update` when a mapped job changes state;
- `translation:error` for supervisor or model-service errors;
- `translation:idle` when no actionable Web-managed work remains.

The existing library watcher still triggers a rescan when the `.srt` is exported. That rescan establishes the final `Translated` state.

## Web UI

The existing card checkboxes remain the only selection mechanism. The bulk action bar adds a `Translate` action.

Cards display compact status tags:

- `Unsupported`
- `Queued`
- `Translating`
- `Translated`
- `Failed`

An eligible video with no work has no translation tag. A translated or unsupported video remains selectable because the same selection also drives Move, New Folder, and Remove. The Translate action filters the selected set and reports the counts it skipped.

After submission, the UI clears the selection and updates from the API response and SSE events. Videos in `Queued` or `Translating` state cannot be moved, renamed, or removed because queue jobs identify inputs by absolute path. Cancellation and forced file operations are outside this version's scope.

A failed job can be retried by selecting the video and choosing `Translate` again. Since failed jobs are not active duplicates, the submission creates a new queue job and preserves the prior failure for diagnostics.

## Lifecycle

### Browser tab closes

No backend process exits, so translation continues and the UI catches up from library state and SSE after reopening.

### Browser backend stops normally

The TranslationManager asks the queue runner to terminate. The runner stops its worker, stops only the llama.cpp process it owns, releases the stopped worker's active lease, and exits. Queue rows and pipeline checkpoint workspaces remain intact.

### Browser backend or machine stops unexpectedly

The running task remains leased until its lease expires. With the current default, recovery may wait up to approximately five minutes. On the next Browser startup, the manager detects actionable work and restarts the runner. Pipeline resume reuses valid completed artifacts.

### Queue becomes idle

When no actionable whole-mode task remains, the queue runner exits and stops only the llama.cpp process it started. If a new job arrives during runner shutdown, the TranslationManager's reconciliation restarts a runner after the previous child exits.

## Error Handling and Safety

- Preflight failure returns a specific missing or invalid dependency and leaves the batch unsubmitted.
- llama.cpp startup or health failure leaves submitted work queued, emits a global translation error, and stops reconciliation rather than retrying in a tight loop. A later submission or Browser restart triggers another reconciliation attempt.
- Pipeline failures use the queue's existing retry limit. Exhausted jobs become `Failed` and do not block later jobs.
- Queue submission is idempotent for an already active input and workspace.
- The server never accepts a client-provided filesystem path for translation; it resolves IDs through the index.
- Both submission and execution recheck library-root containment and same-stem subtitle state.
- `Queued` and `Translating` videos cannot undergo path-changing or destructive Web operations.
- The supervisor tracks child ownership and never terminates an externally started llama.cpp server.
- Shutdown never removes media, subtitles, queue data, logs, or checkpoint workspaces.

## Testing Strategy

### Translator tests

- JSON queue status is valid, stable, and contains the required job and task fields.
- Active duplicate submission remains idempotent.
- Whole-mode jobs run one video end to end before the next job starts.
- A same-stem `.srt` found before execution completes the job as skipped without changing the subtitle.
- Graceful worker release requeues only tasks owned by that stopped worker.
- Expired leases remain recoverable after an unexpected stop.
- Existing retry and checkpoint-resume tests continue to pass.

### Runner tests

Use fake executables and health endpoints to verify:

- preflight reports each missing dependency as structured JSON;
- the first actionable job starts llama.cpp and one worker;
- multiple jobs reuse one llama.cpp process;
- an idle queue stops owned processes;
- a healthy external llama.cpp server is reused and not stopped;
- termination stops the worker before releasing its lease;
- process errors are surfaced without deleting queue or checkpoint data.

### Web backend tests

- Scanner output distinguishes MP4 eligibility and same-stem subtitle presence.
- Batch translation validates IDs, root containment, MP4 eligibility, subtitle presence, and active duplicates.
- Preflight failure submits no jobs.
- Successful and partially failed submissions return accurate categorized IDs.
- TranslationManager reconciliation starts at most one runner.
- Startup resumes actionable work and graceful shutdown stops owned children.
- Queue state maps to the documented UI statuses, with `.srt` presence taking precedence.
- Translation SSE events are formatted and published on state changes.
- Move, rename, and trash endpoints reject videos that are queued or translating.

### Web client and workflow tests

- Pure client helpers map status to tags and identify translatable selected IDs.
- The bulk action bar exposes Translate and handles queued and skipped counts.
- Busy translation state disables path-changing card actions.
- Styles cover each translation tag and disabled state.
- Runtime manifest validation requires both Translator paths.
- Build and install workflows package the binary, runner, and helper with the intended modes.
- The focused Browser, Translator, and workflow suites pass, followed by `make test`.

## Acceptance Scenarios

1. Selecting three untranslated MP4 files and choosing Translate submits three jobs and processes exactly one video end to end at a time.
2. Selecting a translated MP4, an untranslated MP4, and a non-MP4 submits only the untranslated MP4 and reports both skipped categories.
3. Closing and reopening the browser tab does not interrupt active translation.
4. Stopping the Browser backend pauses work; restarting it resumes from valid checkpoints.
5. The final `.srt` triggers a rescan and the card becomes `Translated`.
6. When all actionable whole-mode jobs finish, the worker and Web-owned llama.cpp process stop.
7. If model or executable configuration is invalid, no batch jobs are created and the UI displays a specific actionable error.

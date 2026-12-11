# video-translator

Local-first CLI for turning Japanese MP4 speech into subtitle files:

- `video.srt`: Taiwan Traditional Chinese translation
- `video.ja.srt`: optional Japanese ASR transcript when `--export-ja-srt` is requested

The translated `video.srt` is intentionally the default same-stem output because common players auto-load it next to the MP4.

## Current Scope

This MVP is optimized for Japanese speech to Traditional Chinese subtitles on macOS Apple Silicon. It uses a C++17 core for file planning, checkpointing, resume, JSONL intermediate artifacts, and SRT export. Model inference is delegated to replaceable local tools:

- ASR: `whisper.cpp`
- Translation: llama.cpp server or Ollama through an OpenAI-compatible HTTP adapter
- Audio extraction: `ffmpeg`

## Build

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

## Prepare Local Runtimes

Install `ffmpeg`, `whisper.cpp`, and llama.cpp. The repository root's
`make bootstrap` diagnoses all three and can install the supported Homebrew
formulae when explicitly authorized. Python is not required by the active
translator build or test suite.

For whisper.cpp on Apple Silicon:

```sh
cmake -S /path/to/whisper.cpp -B /path/to/whisper.cpp/build -DGGML_METAL=ON -DCMAKE_BUILD_TYPE=Release
cmake --build /path/to/whisper.cpp/build --target whisper-cli -j 10
cd /path/to/whisper.cpp
bash models/download-ggml-model.sh large-v3-turbo
```

The default translator is the 19.8 GB `UD-Q5_K_M` quantization of
Qwen3.8-27B. For the installed MyTube CLI, install and persist it without a
separate source checkout or hand-written `curl` command:

```sh
mytube model install
mytube configure --show
```

This stores the GGUF under
`${XDG_DATA_HOME:-$HOME/.local/share}/mytube/models`, verifies its pinned size
and SHA-256, and writes the selected model and discovered `llama-server` path to
`${XDG_CONFIG_HOME:-$HOME/.config}/mytube/config.json`. To start the same
OpenAI-compatible endpoint manually:

```sh
llama-server \
  -m "${XDG_DATA_HOME:-$HOME/.local/share}/mytube/models/Qwen3.8-27B-UD-Q5_K_M.gguf" \
  --host 127.0.0.1 \
  --port 18080 \
  --alias qwen3.8-27b-local \
  -ngl all \
  -c 4096 \
  --reasoning off
```

The CLI also sends `chat_template_kwargs.enable_thinking=false` for llama.cpp requests, which helps prevent thinking-only responses from becoming blank subtitles.

Empty or whitespace-only completions are retried once per segment with an
explicit nonempty-output clarification. Both calls are recorded in performance
metrics. A second empty completion fails instead of publishing a blank subtitle;
reasoning text is never substituted for translation. Cancellation prevents the retry.

## Run

The easiest path is the wrapper script. It accepts either one video file or a directory. For a single file, it starts llama.cpp server when needed, waits for `/health`, runs the subtitle pipeline, and stops the server it started unless `--keep-server` is passed.
Executable defaults are resolved from `PATH`; the default GGUF location is the
XDG MyTube models directory above. Installed `mytube browse` runs additionally
receive the persistent settings written by `mytube configure`.

```sh
./scripts/run.sh /path/to/video.mp4
```

For a whole directory, pass the folder to the same script. It scans recursively, skips MP4 files that already have a same-stem `.srt`, starts llama.cpp server once for the whole batch, and reuses it for every pending video.

```sh
./scripts/run.sh ~/Downloads
```

Useful checks and overrides:

```sh
./scripts/run.sh --dry-run /path/to/video.mp4
./scripts/run.sh --dry-run ~/Downloads
./scripts/run.sh --scan-only ~/Downloads
./scripts/run.sh --queue auto /path/to/video.mp4
./scripts/run.sh --queue auto ~/Downloads
./scripts/run.sh --keep-server /path/to/video.mp4
./scripts/run.sh --export-ja-srt /path/to/video.mp4
./scripts/run.sh --export-ja-srt ~/Downloads
./scripts/run.sh --keep-workspace-audio /path/to/video.mp4
./scripts/run.sh --show-performance /path/to/video.mp4
./scripts/run.sh --stop-on-error ~/Downloads
./scripts/run.sh --workspace-root "$HOME/translate-output" /path/to/video.mp4
```

Use `--no-resume` when comparing translators so a completed translation
checkpoint from a previous model is not reused.

Use `--no-resume` when comparing ASR models on the same video; otherwise a
previous `asr.ja.jsonl` checkpoint can be reused.

`run.sh` is the single local runner for both files and folders.

## Local Queue Workers

Queue mode lets multiple CLI users submit work without racing over the
same video workspace. Submissions are stored in:

```text
$HOME/translate-output/_queue/queue.sqlite
```

Before submitting Web-managed work, validate the configured runtime without
starting llama.cpp or changing the queue:

```sh
./scripts/run.sh preflight --json --plain
```

The command writes one JSON document with `ok` and an `errors` array. Each error
identifies the configured dependency name, path, and message; an invalid runtime
exits with status 2. The same environment variables and path overrides used by
normal runs are authoritative. An installed runner also looks for an executable
`../video-translator` sibling before falling back to the source-tree build path.
JSON escaping covers ordinary UTF-8 paths and every control byte that can reach
Bash through an argument or environment value (U+0001 through U+001F). U+0000
cannot be represented in a POSIX argument or environment entry, or stored in a
Bash variable, so it cannot reach preflight; this is a platform boundary rather
than silent JSON truncation.

Web-managed whole-video jobs can be processed sequentially with one draining
worker:

```sh
./scripts/run.sh queue-drain --worker-id web-worker-1 --plain
```

Queue drain automatically selects a local llama.cpp endpoint. It checks the
configured `LLAMA_PORT` first, then the remaining ports from 18080 through
18089. A candidate is reused only when `/health` is ready and `/v1/models`
contains the exact `TRANSLATOR_MODEL`; an incompatible listener is skipped. If
no compatible server is running, the runner starts llama.cpp on the first
available candidate and advances again if startup loses a bind race. You do not
need to discover a port or prefix normal `mytube browse` use with
`LLAMA_PORT=...`.

### Endpoint routing

`TRANSLATOR_ENDPOINTS` makes queue drain try an ordered list of translation
routes and use the first available one. Entries are comma-separated: `local`
is the managed llama.cpp broker described above, and `NAME|BASE_URL[|MODEL]`
is any OpenAI-compatible server (llama.cpp, SGLang, vLLM, and so on). The
default is `local`.

```sh
TRANSLATOR_ENDPOINTS='spark|http://dgx-spark:30000/v1|qwen38,local' \
  ./scripts/run.sh queue-drain --worker-id web-worker-1 --plain
```

A remote route is selected only when `BASE_URL/models` answers within the
health deadlines and lists `MODEL`, which defaults to `TRANSLATOR_MODEL`.
Unreachable or incompatible routes are skipped, so the example uses the spark
server when it is up and otherwise starts or reuses local llama.cpp. Routes are
chosen once per drain, and managed jobs use the selected route's base URL and
model. Preflight requires `LLAMA_SERVER` and `LLAMA_MODEL` only when `local` is the
sole route. As a fallback, an incomplete local runtime can still reuse a running
compatible llama.cpp server but never starts one, so a remote-first setup needs
no local GGUF. ASR still runs locally and always requires `WHISPER_MODEL`. Persist routes
with `mytube configure --translator-endpoints ROUTES`.

When `--json-events` is supplied, queue drain reserves stdout for bounded JSONL
events describing rejected candidates and routes, the selected `reused`,
`started`, or `remote` endpoint, or a terminal broker error. The Browser consumes these events and
shows the chosen endpoint without parsing terminal text. If the runner starts
llama.cpp itself, it keeps that one server for the entire drain and stops it
when the worker finishes. Existing compatible servers and incompatible services
are never signalled. On `INT`, `TERM`, or normal exit, the runner stops
and waits for the worker's complete process group, including active media/model
subprocesses, before releasing only that worker ID's active leases. It then stops
only the llama.cpp process it owns. Queue rows and checkpoint workspaces remain
in place for resume. Shutdown uses a bounded grace period and then stops an
unresponsive worker group before reaping its leader, so lease and server cleanup
cannot wait forever on a stopped or `TERM`-ignoring worker. The whole-task worker
rechecks for a same-stem `.srt` before pipeline execution and also commits the
final SRT with an atomic no-overwrite operation. If a subtitle appears while the
pipeline is running, that file is preserved, the queue job succeeds with the
`subtitle_exists` disposition, and completed ASR and translation checkpoints
remain available.

Health requests use a 1-second connection timeout and a 3-second total request
timeout. llama.cpp readiness has one strict 180-second wall deadline: the
runner owns the complete polling/probe group and stops it at that deadline, so
two sequential health requests cannot extend the wait. Shutdown also kills and
reaps a live probe group immediately, even when one health request has a longer
per-request timeout. The readiness deadline and cleanup escalation watchdogs
run outside the Browser runner's process group, so its group `TERM` cannot
cancel their wall deadlines. A llama.cpp process started by the runner has its
own process group. Cleanup gives that owned group 3 seconds after `TERM`, then
sends `KILL` and allows 1 second for reaping. A healthy endpoint that was already
running is never added to that owned group and is never signalled.

Directory mode keeps a raw PID file for compatibility and a sibling ownership
record containing a per-batch token, PID, PGID, process-start fingerprint, and
command fingerprint. Cleanup signals the group only while every field still
identifies the exact server launched for that batch. Corrupt, incomplete,
stale, or reused records are removed without signalling their target.

Graceful queue cleanup gives the worker group 5 seconds after `TERM` and 1
second after `KILL`. It then bounds worker-lease release to 2 seconds plus a
1-second `TERM` grace and 1-second KILL settlement before the 3+1-second owned
server cleanup. The default sequential worst case is therefore 14 seconds.
An interruption during readiness instead budgets probe KILL settlement before
lease release and server cleanup; the runner validates the slower of those two
possible paths. Once cleanup begins, repeated `INT` or `TERM` signals are
ignored until the owned groups are stopped, so they cannot abandon an active
cleanup pass. The selected worst case plus a fixed 1-second scheduling margin
must stay strictly below `VIDEO_TRANSLATOR_RUNNER_OUTER_GRACE_SECONDS` (16
seconds by default and supplied by the Browser manager). Invalid numbers and
unsafe override combinations fail before an owned worker or server starts.
These advanced overrides keep short test or special deployment deadlines
explicit:

```text
VIDEO_TRANSLATOR_CURL_CONNECT_TIMEOUT_SECONDS
VIDEO_TRANSLATOR_CURL_MAX_TIME_SECONDS
VIDEO_TRANSLATOR_LLAMA_READY_TIMEOUT_SECONDS
VIDEO_TRANSLATOR_OWNED_PROCESS_TERM_GRACE_SECONDS
VIDEO_TRANSLATOR_OWNED_PROCESS_KILL_WAIT_SECONDS
VIDEO_TRANSLATOR_QUEUE_WORKER_TERM_GRACE_SECONDS
VIDEO_TRANSLATOR_QUEUE_WORKER_KILL_WAIT_SECONDS
VIDEO_TRANSLATOR_QUEUE_RELEASE_TIMEOUT_SECONDS
VIDEO_TRANSLATOR_QUEUE_RELEASE_TERM_GRACE_SECONDS
VIDEO_TRANSLATOR_RUNNER_OUTER_GRACE_SECONDS
```

The Browser submits each eligible MP4 as a `whole` job:

```sh
./scripts/run.sh --queue-submit --queue-mode whole \
  --translator-endpoint-policy managed /path/to/video.mp4
```

Managed jobs receive the broker-selected base URL and model when a worker runs
them, so a job queued for the local model can run on a remote route. Browser submissions use this policy. Direct CLI
runs and queue submissions default to `pinned`, so an explicitly configured
custom or remote endpoint keeps its previous behavior. Existing strict
`canonical-v1` whole jobs using llama.cpp on loopback ports 18080 through 18089
are treated as managed when they predate the policy field; other legacy rows
remain pinned.

For Browser-originated jobs, the runner also receives a complete internal
`canonical-v1` containment contract: the indexed logical input path, canonical
input and permitted library root, and decimal device/inode identities for the
root and input. The Browser captures it while reserving the selected paths and
revalidates it immediately before invoking the runner. The executable validates
it again before inserting a queue row. A worker repeats the validation before
pipeline setup, before staging files adjacent to the video, and inside the
terminal lease-ownership fence. Root replacement, input replacement, and
symlink redirection therefore fail with a `containment:<category>:` error rather
than publishing outside the captured library.

For strict jobs, those checks are descriptor-bound on macOS and Linux. The
worker traverses the canonical root and input components with `openat` and
`O_NOFOLLOW`, verifies the opened device/inode values, hashes the already-open
input with `pread`, and gives ffmpeg that descriptor through `/dev/fd/0`.
Adjacent subtitle temporaries, garbage collection, no-clobber installation, and
replacement use a pinned parent directory plus `fstatat`/`unlinkat`/`linkat`/
`renameat`. Immediately before commit, the ownership-fenced worker reopens the
root and parent and requires the same directory identity used for staging.
Only an adjacent entry observed as a regular file with
`AT_SYMLINK_NOFOLLOW` can produce the `subtitle_exists` disposition. A
directory, FIFO, device, socket, or symlink (including a symlink to a regular
file) fails with `containment:output_conflict:` and is never followed, removed,
or replaced. The same classification applies when an entry appears at the
final no-clobber installation fence.

Active-job deduplication also includes the strict contract. A strict whole-job
submission can reuse only an active whole job with the identical contract; it
fails with `containment:job_contract_conflict:` rather than reusing a legacy,
stage-mode, or differently constrained job for the same canonical input.

The containment flags are an internal Browser-to-runner interface and must be
supplied as one complete contract. Existing manual CLI and directory submissions
that omit them retain their prior path-based behavior; they are not silently
upgraded to a Browser security contract.

A whole task runs audio extraction, ASR, translation, and export before the
worker leases the next video. This is the Web queue's one-video-at-a-time
contract; the existing `stage` mode remains available for CLI-managed workers.
Job submission performs its active-job recheck and initial job/task inserts in
one SQLite write transaction, so concurrent submitters receive the same active
job and a failed initial-task insert cannot leave a job that blocks later work.

Inspect the persistent queue without changing it:

```sh
./build/video-translator queue-status --json --page-size 100 \
  --workspace-root "$HOME/translate-output"
```

The JSON document contains a `jobs` array and a nullable `nextCursor`. Pass a
non-null cursor back with `--cursor TOKEN`; page size must be from 1 through 100
and defaults to 100. A cursor pins the first page's maximum job ID, so jobs added
during a traversal are deferred to the next traversal instead of shifting the
current pages. Machine pages contain every queued or running whole job plus only
the latest terminal whole job per displayed input path. A durable SQLite
projection keeps this steady-state read proportional to relevant rows rather
than total terminal history. Non-JSON `queue-status` remains the unpaginated,
full-history operator view.

Each machine job reports `id`, `inputPath`,
`canonicalInputPath`, `containmentPolicy`, `workspaceRoot`, `mode`, `status`, and
`disposition`, plus `translatorEndpointPolicy` (`managed` or `pinned`) and its
tasks. For strict Browser jobs, `inputPath` remains the
indexed logical path used for UI mapping, while `canonicalInputPath` is the path
the worker executes. Legacy rows report their existing input path as both the
logical and canonical path and have an empty containment policy. Task entries
include stage and status, worker ownership, attempt count, availability and lease
timestamps, and the latest error. The Browser uses this interface instead of
reading SQLite or parsing terminal-oriented output.

`queue-drain` releases an interrupted worker automatically after stopping and
waiting for that worker's process group. For manual recovery, stop the worker
first and then release only its leases:

```sh
./build/video-translator queue-release-worker \
  --worker-id web-worker-1 \
  --workspace-root "$HOME/translate-output"
```

Lease release requeues running tasks owned by that exact worker ID and preserves
queue rows and checkpoint artifacts. Unexpected process or machine stops still
recover through normal lease expiry; do not release a worker that is still
running. While a task is active, the worker renews both its lease and heartbeat.
If renewal shows that another worker owns the task, the active pipeline is
cancelled and the stale worker cannot complete, fail, or skip the replacement
worker's task.

Recommended smart mode:

```sh
./scripts/run.sh --queue auto /path/to/video.mp4
./scripts/run.sh --queue auto ~/Downloads
```

With `--queue auto`, the runner checks for an active local queue worker. If a
worker heartbeat is present, the input is submitted to the queue. If no worker is
active, the runner falls back to direct execution; direct execution still reuses
an already-running llama.cpp server when `/health` is healthy, or starts its own
server when needed.

Submit a single video without running it immediately:

```sh
./scripts/run.sh --queue-submit --queue-mode stage /path/to/video.mp4
```

Submit every pending MP4 from a directory:

```sh
./scripts/run.sh --queue-submit --queue-mode stage ~/Downloads
```

Inspect active worker heartbeats:

```sh
./build/video-translator queue-workers --workspace-root "$HOME/translate-output"
```

Run a conservative all-stage worker:

```sh
./scripts/run.sh worker --worker-id worker-1 --stages audio,asr,translate,export
```

Start with one all-stage worker. After measuring GPU contention, you can try split
workers:

```sh
./scripts/run.sh worker --worker-id asr-1 --stages audio,asr
./scripts/run.sh worker --worker-id translate-1 --stages translate,export
```

If split workers improve wall clock time without making ASR or translation stage
medians much slower, overlap is useful on the machine. If both stages slow down
sharply, Whisper and the LLM are contending for the same GPU resources; use one
all-stage worker.

## Performance Summary

After a run, print the latest job's Whisper and LLM metrics from the terminal:

```sh
./scripts/run.sh performance
```

Useful overrides:

```sh
./scripts/run.sh performance --workspace-root "$HOME/translate-output"
./scripts/run.sh performance --db "$HOME/translate-output/<job>/job.sqlite"
./scripts/run.sh performance --limit 10
```

The summary shows stage timings, Whisper duration and segment count, LLM latency,
token totals, tokens/sec, token source, and the slowest translated segments.
Pass `--show-performance` to `run.sh` when you want the same
summary printed automatically after successful runs.

Use the lower-level CLI directly when you want full control:

```sh
./build/video-translator \
  --workspace-root "$HOME/translate-output" \
  --ffmpeg "$(command -v ffmpeg)" \
  --whisper-cli "$(command -v whisper-cli)" \
  --whisper-model /path/to/ggml-large-v3-turbo.bin \
  --curl "$(command -v curl)" \
  --translator llamacpp \
  --translator-model qwen3.8-27b-local \
  --translator-base-url http://127.0.0.1:18080/v1 \
  /path/to/video.mp4
```

For an input `/path/to/video.mp4`, outputs are written next to the video:

```text
/path/to/video.srt
```

Japanese ASR remains available in the internal `artifacts/asr.ja.jsonl`. Add `--export-ja-srt` when you also want a sibling `/path/to/video.ja.srt`.

Internal artifacts are written under:

```text
$HOME/translate-output/<video-stem-slug>-<content-hash>/
```

That workspace contains `job.sqlite`, whisper JSON, ASR JSONL, translated JSONL, and per-segment translation request JSON. The extracted `audio.wav` is deleted after a successful export by default because it is large and can be recreated from the source video. Pass `--keep-workspace-audio` when you need to keep it for debugging.

## Resume

Resume is enabled by default. A completed job returns quickly when ASR, translation, and export artifacts exist, even if the reusable `audio.wav` cleanup has already run. Use `--no-resume` to force the current run to redo the pipeline.

The current pipeline checkpoints these stages:

- audio extraction
- Japanese ASR
- Traditional Chinese translation
- SRT export

Translation responses with empty `content` are rejected instead of being written as blank subtitles.

## Fixture Mode

For a fast local smoke test without model runtimes:

```sh
mkdir -p /private/tmp/video-translator-fixture
touch /private/tmp/video-translator-fixture/sample.mp4
./build/video-translator \
  --fixture \
  --workspace-root /private/tmp/video-translator-fixture/workspace \
  /private/tmp/video-translator-fixture/sample.mp4
```

## Notes

In restricted or sandboxed development environments, whisper.cpp may be unable to access Metal acceleration. Run the same command in an environment with the required hardware access when that occurs.

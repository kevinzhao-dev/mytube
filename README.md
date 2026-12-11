# MyTube

MyTube is a keyboard-first toolkit for browsing, playing, and generating subtitles for local video libraries.

- **Browse:** scan and filter a local library in a web interface.
- **Play:** launch videos through the Go `pp` wrapper around `mpv`.
- **Translate:** generate subtitles with whisper.cpp and an OpenAI-compatible translation endpoint.

## Requirements

Production support currently targets macOS on Apple Silicon with:

- Bash 3.2 or newer.
- Go 1.22 or newer.
- Node.js 20.19 or newer in the 20.x line, or Node.js 22.12 or newer.
- npm compatible with `apps/web/package-lock.json`.
- CMake and CTest 3.20 or newer.
- A C++17 compiler and SQLite3 development files.
- `mpv`, `ffmpeg`, `ffprobe`, whisper.cpp's `whisper-cli`, and llama.cpp's
  `llama-server`.

## Quick start

The root workflow provides five commands:

```sh
make bootstrap
make build
make test
make install
make clean
```

`make bootstrap` diagnoses missing or incompatible dependencies by default. It prints the exact Homebrew command but does not mutate the system. To authorize one deduplicated Homebrew installation followed by a complete recheck, run:

```sh
INSTALL_SYSTEM_DEPS=1 make bootstrap
```

The supported formulae include `whisper-cpp` and `llama.cpp`, so neither
runtime requires a source checkout under a developer-specific `~/Workspace`
path. Bootstrap never installs Homebrew, uses `sudo`, or downloads models.
After dependencies pass, it runs `npm ci` for the Browser and configures the
Translator under `.build/translator`.

To install and browse a library, use:

```sh
make bootstrap
make test
make install
command -v mytube
mytube model install
mytube browse ~/Downloads
```

The default executable is `$HOME/.local/bin/mytube`; ensure `$HOME/.local/bin` is on `PATH` before running it. Node.js remains a production prerequisite because the installed CLI runs the packaged Browser backend with Node.
`mytube model install` downloads the 19,771,509,664-byte Qwen3.8 27B Q5 GGUF,
so allow roughly 18.5 GiB of free space and download time before translation.
Browsing and playback do not require that model download.

## Local inference setup

MyTube treats executable runtimes as system dependencies and large models as
user data. It does not clone third-party repositories into the MyTube checkout
or assume that the author and user have the same home-directory layout.

The supported setup is:

```sh
INSTALL_SYSTEM_DEPS=1 make bootstrap  # installs llama.cpp when missing on macOS
make install
mytube model install                  # resumable, size- and SHA-256-verified
mytube configure --show
```

The managed GGUF and persistent configuration live outside both the Git
checkout and installation prefix:

```text
${XDG_DATA_HOME:-$HOME/.local/share}/mytube/models/
└── Qwen3.8-27B-UD-Q5_K_M.gguf

${XDG_CONFIG_HOME:-$HOME/.config}/mytube/
└── config.json
```

The model URL is pinned to its upstream revision and the completed file must
match SHA-256
`2de73110cb254cbf09b54b717578dadff12ef1194e7271527e68202f39ba4bfd`
before MyTube activates it. An interrupted transfer remains as a `.partial`
file and resumes on the next `mytube model install`; a checksum mismatch is
removed rather than activated.

To use an existing llama.cpp build or GGUF instead, configure absolute paths:

```sh
mytube configure \
  --llama-server /path/to/llama-server \
  --llama-model /path/to/model.gguf \
  --translator-model my-local-model
```

`mytube configure` also discovers missing `llama-server`, `whisper-cli`,
`ffmpeg`, and `curl` paths from `PATH`. Explicit process environment variables
remain the highest-precedence override, so existing automation continues to
work. Use the same command to configure a separately downloaded whisper.cpp
model with `--whisper-model /path/to/ggml-model.bin`.

## Using MyTube

### Browse a library

Run `mytube browse` with an optional library path:

```sh
mytube browse ~/Downloads
```

The command starts the Browser in the foreground, preferring
`http://127.0.0.1:5174` and selecting the next available port in ascending
order when it is occupied. It prints and attempts to open the selected address,
and owns the backend until `Ctrl-C` stops it.

The Browser is local-only: it refuses non-loopback bind hosts and rejects HTTP
requests whose `Host` or `Origin` is not loopback. It is not intended to be
exposed through a LAN address or reverse proxy. Path-changing operations also
verify canonical directory containment and reject symlink components before
moving, renaming, creating, or trashing library content.

### Playback audio

The Browser starts in automatic audio mode. On macOS, built-in speakers start
muted and recognized headphones (including AirPods and wired headphones) start
with sound. Only the current default output is considered. Unknown outputs and
unavailable detection default to muted. The Browser refreshes the checkbox when
the output changes and checks again immediately before launching playback.
Change **Play muted** to override this for the session, or choose **Auto audio**
to return to automatic detection. This controls newly launched playback.

### Translate videos

In the Browser, choose **Translate eligible (N)** beside the Videos heading to
queue every eligible video in the current view. To translate only part of the
view, use the clearly labeled **Select** control on each card, then choose
**Translate** from the bulk action bar. Only MP4 files without a same-stem
regular `.srt` are submitted. The Browser reports translated and unsupported
selections as skipped, and normal translation never overwrites an existing subtitle. A failed
MP4 can be selected and submitted again.

To regenerate subtitles, choose **Re-translate** in a video's **…** menu, or
select several videos and choose **Re-translate** in the bulk action bar.
This runs a fresh pipeline, bypassing saved results, and replaces the existing
subtitle only after successful completion. The old subtitle stays available
while the job is queued or running, and if the attempt fails. Unsupported and
already-busy videos are skipped.

Web submissions are bound to the active library at selection time. The Browser
captures the canonical library and video paths plus their filesystem identities,
then the queue submission and worker recheck that contract before execution and
subtitle publication. The worker pins the input as an already-open descriptor,
feeds that descriptor to extraction, and publishes adjacent subtitles through
no-follow directory descriptors. A video, parent directory, or library root that
is moved, replaced, or redirected through a symlink is rejected instead of being
read or written outside the selected library. Queue status keeps the indexed path
used by the Browser and reports the canonical execution path separately.

Cards show translation state with these tags:

- `Unsupported`: the selected video is not an MP4.
- `Queued`: a whole-video job is waiting for the Web worker.
- `Translating`: the worker is processing that video.
- `Translated`: the filesystem reports a same-stem `.srt` regular file beside the video.
- `Failed`: the latest relevant queue job exhausted its attempts.

An idle, eligible MP4 has no translation tag. Queued and translating videos
remain selectable, but cannot be moved, renamed, or removed until their active
job finishes.

Closing the browser tab does not stop translation because the queue worker
belongs to the `mytube browse` backend. Stopping that backend with `Ctrl-C`
pauses work gracefully: queue rows and checkpoint workspaces remain intact, and
the next Browser start resumes actionable whole-video jobs. The queue runner
automatically brokers a local llama.cpp endpoint; normal Browser use does not
need an `LLAMA_PORT=...` prefix. It checks the preferred `LLAMA_PORT` first and
then ports 18080 through 18089, reuses an endpoint only when it exposes the exact
configured model, and otherwise starts an owned llama.cpp server on the first
available candidate. An unrelated listener such as Open WebUI is skipped and
is never signalled. The Browser reports whether it reused or started the chosen
endpoint. An owned server stops when the Web queue becomes idle or the Browser
backend shuts down.

Backend shutdown ends connected event streams immediately and uses explicit
deadlines for Translator commands, runner process-group cleanup, app resources,
and HTTP connections. A cleanup timeout still closes HTTP and makes the backend
exit unsuccessfully for diagnosis; it never removes the persistent queue or
checkpoint workspaces. Preflight, queue-status, and submission commands each run
in an isolated captured process group, so timeout or output-limit cleanup stops
their descendants as well as the command leader.
Queue status is read in deterministic pages of at most 100 jobs, with the
existing per-command output cap applied to every page. The backend assembles all
pages before replacing cached translation state and fails explicitly—without
silently truncating active jobs—if the relevant snapshot exceeds 10,000 jobs or
a cursor/page is invalid. Every page is also checked against the executable's
complete whole-job/task schema before it can replace cached busy-path state.

To translate on another machine first and fall back to local llama.cpp,
configure ordered endpoint routes. Each remote route is an OpenAI-compatible
base URL plus the model id its `/models` response lists; `local` is the managed
llama.cpp broker:

```sh
mytube configure --translator-endpoints 'spark|http://dgx-spark:30000/v1|qwen38,local'
```

The queue tries each route in order when a drain starts and reports the chosen
endpoint in the Browser. Pass an empty value to restore the local-only default.
See `components/translator/README.md` for the route format.

The Browser has no translation settings page. Use `mytube configure` for
persistent local settings; `mytube browse` reads that file before it launches
the Browser backend. The same environment variables remain available as
per-process overrides and take precedence over the saved values:

| Variable | Purpose |
| --- | --- |
| `VIDEO_TRANSLATOR_WORKSPACE_ROOT` | Queue database, checkpoints, and logs; defaults to `$HOME/translate-output` |
| `FFMPEG`, `CURL` | Media and HTTP executable paths |
| `WHISPER_CLI`, `WHISPER_MODEL` | whisper.cpp executable and model paths |
| `LLAMA_SERVER`, `LLAMA_MODEL` | llama.cpp server executable and GGUF paths; configured automatically by `mytube model install` |
| `LLAMA_HOST`, `LLAMA_PORT` | Local host and preferred port; managed Web work falls through ports 18080–18089 |
| `TRANSLATOR_MODEL` | Model name sent to the translation endpoint |
| `TRANSLATOR_ENDPOINTS` | Ordered translation routes, for example `spark\|http://dgx-spark:30000/v1\|qwen38,local`; defaults to `local` |
| `LLAMA_CONTEXT`, `LLAMA_N_GPU_LAYERS` | llama.cpp context and GPU-layer settings |
| `VIDEO_TRANSLATOR_CURL_CONNECT_TIMEOUT_SECONDS`, `VIDEO_TRANSLATOR_CURL_MAX_TIME_SECONDS` | llama.cpp health connection and request deadlines |
| `VIDEO_TRANSLATOR_LLAMA_READY_TIMEOUT_SECONDS` | Strict overall llama.cpp readiness wall deadline, including every health probe |
| `VIDEO_TRANSLATOR_OWNED_PROCESS_TERM_GRACE_SECONDS`, `VIDEO_TRANSLATOR_OWNED_PROCESS_KILL_WAIT_SECONDS` | Owned llama.cpp group TERM and KILL-settlement bounds |
| `VIDEO_TRANSLATOR_QUEUE_WORKER_TERM_GRACE_SECONDS`, `VIDEO_TRANSLATOR_QUEUE_WORKER_KILL_WAIT_SECONDS` | Queue-worker group TERM and KILL-settlement bounds |
| `VIDEO_TRANSLATOR_QUEUE_RELEASE_TIMEOUT_SECONDS`, `VIDEO_TRANSLATOR_QUEUE_RELEASE_TERM_GRACE_SECONDS` | Lease-release command and TERM-grace bounds |

Installed Browser launches resolve `VIDEO_TRANSLATOR_BIN` and the packaged
runner automatically. Saved inference settings are user-owned and are not
embedded in `mytube.runtime.json`. The Browser supplies its outer runner grace to the shell;
the shell rejects inner cleanup overrides whose slower worker or live-readiness
cleanup sequence plus a one-second margin would reach that outer deadline.
Readiness probes and escalation watchdogs have owned process groups, so Browser
group termination cannot leave a long health request behind or cancel inner
deadline enforcement. See
`components/translator/README.md` for defaults, preflight, queue inspection,
and lower-level commands.

### Play videos

Use `pp` with a directory or a video file. A file starts playback at that item within its containing directory's playlist.

```sh
pp ~/Downloads
pp ~/Downloads/example.mp4
pp --no-autoplay ~/Downloads
pp --mute ~/Downloads
```

### Generate subtitles

Download the default Qwen3.8-27B `UD-Q5_K_M` translation model before the
first run:

```sh
mkdir -p ~/Workspace/llama.cpp/models
curl -L --fail --continue-at - \
  -o ~/Workspace/llama.cpp/models/Qwen3.8-27B-UD-Q5_K_M.gguf \
  'https://huggingface.co/unsloth/Qwen3.8-27B-GGUF/resolve/main/Qwen3.8-27B-UD-Q5_K_M.gguf?download=true'
```

From `components/translator`, use the local runner with one video or a directory:

```sh
./scripts/run.sh /path/to/video.mp4
./scripts/run.sh ~/Downloads
```

The directory form scans recursively and skips MP4 files that already have a same-stem `.srt`. See `components/translator/README.md` for model endpoint setup, queue operation, resume behavior, and supported flags.

## Build artifacts

`make build` writes root-owned outputs and Go caches below `.build`:

```text
.build/
├── bin/mytube
├── bin/pp
├── browser-runtime/
│   ├── LICENSE
│   ├── node_modules/express/
│   └── src/server/server.mjs
├── cache/go-build/
├── cache/go-path/
├── translator-runner/
│   ├── lib-endpoint-broker.sh
│   ├── lib-terminal-ui.sh
│   └── run.sh
├── translator/video-translator
└── web/
    ├── index.html
    └── assets/
```

It does not write the component build directories used by standalone component workflows.

## Installation

The default `PREFIX` is `$HOME/.local`. `make install` builds and transactionally installs:

```text
$PREFIX/
├── bin/
│   ├── mytube
│   ├── mytube.runtime.json
│   └── pp
├── libexec/mytube/
│   ├── browser/
│   │   ├── LICENSE
│   │   ├── node_modules/express/
│   │   └── src/server/server.mjs
│   ├── translator/
│   │   ├── lib-endpoint-broker.sh
│   │   ├── lib-terminal-ui.sh
│   │   └── run.sh
│   └── video-translator
└── share/mytube/web/
```

`mytube.runtime.json` records the installed Browser entrypoint, static web directory,
Player path, Translator binary, and Translator runner. The Browser runtime and
static production assets are installed together; installation uses the already
packaged runtime and does not download Node packages. Paths may contain spaces.
The runtime manifest deliberately excludes machine-specific model and tool
paths; those belong to the XDG user configuration described above.

For a custom prefix, run:

```sh
make install PREFIX="$HOME/Applications/MyTube"
```

## Configuration

The root workflow accepts these environment variables:

| Variable | Default |
| --- | --- |
| `BUILD_DIR` | `<repository>/.build` |
| `PREFIX` | `$HOME/.local` |
| `BINDIR` | `$PREFIX/bin` |
| `LIBEXECDIR` | `$PREFIX/libexec/mytube` |
| `DATADIR` | `$PREFIX/share/mytube` |
| `JOBS` | detected local CPU count, minimum 1 |
| `INSTALL_SYSTEM_DEPS` | unset; set to `1` only to authorize Homebrew |

`BUILD_DIR` must remain inside the repository without overlapping Git metadata or source and documentation trees. MyTube marks each accepted build root with `.mytube-build-root`; an existing custom directory must be empty or already carry a valid marker. This ownership check lets `make clean` reject unrelated directories before deleting anything.

## Safe cleanup

`make clean` is idempotent and removes only:

```text
.build/
components/player/bin/
components/player/.gocache/
components/player/.gopath/
components/translator/build/
apps/web/dist/
```

It preserves `apps/web/node_modules`, Browser data, caches, logs, local configuration, installed files, media, and every video library's metadata. A `BUILD_DIR` outside the repository, containing traversal, overlapping repository-owned files, escaping through a symlink, or lacking MyTube's ownership marker is rejected before deletion.

## Video library state

The Browser's portable example library root is `~/Downloads`. `mytube browse` accepts an optional library path and keeps each writable library's index, user state, and thumbnails with the videos:

```text
<video-folder>/.mytube/
├── index.json
├── user-state.json
└── thumbnails/
```

The scanner ignores `.mytube`. Installation and cleanup never create, edit, or remove library-local `.mytube` data.

## Current limitations

- macOS on Apple Silicon is the supported production target.
- Web translation is limited to MP4 inputs and processes one whole video at a time.
- MyTube does not install a persistent translation daemon; work pauses when the Browser backend stops.
- State overrides for read-only video libraries are not currently provided.

## Development

Run the full repository suite before submitting changes:

```sh
make test
```

For focused component work, use:

```sh
bash tests/components/player_component_test.sh
bash tests/components/browser_component_test.sh
bash tests/components/translator_component_test.sh
bash tests/workflow/run.sh
```

The component READMEs document their standalone build and runtime commands.

## Contributing

Contributions are welcome. See [CONTRIBUTING.md](CONTRIBUTING.md) for setup, testing, and pull-request guidance.

## License

MyTube is available under the [MIT License](LICENSE).

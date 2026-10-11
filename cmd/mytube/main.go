package main

import (
	"context"
	"errors"
	"flag"
	"fmt"
	"io"
	"os"
	"os/exec"
	"os/signal"
	"path/filepath"
	"strings"
	"syscall"

	"mytube/internal/browse"
	"mytube/internal/installlayout"
	"mytube/internal/models"
	"mytube/internal/runtimeconfig"
)

const topLevelHelp = `Usage: mytube <command> [options]

Commands:
  browse [path]       Open the MyTube Browser for a library
  configure [options] Configure local inference runtime paths
  model install [id]  Download, verify, and configure a managed GGUF
  help                Show this help

Use "mytube <command> --help" for command options.
`

const browseHelp = `Usage: mytube browse [path]

Open the MyTube Browser for a library.
If path is omitted, ~/Downloads is used.
`

const configureHelp = `Usage: mytube configure [options]

Persist local inference runtime paths. Existing values are preserved, and
missing executable paths are discovered from PATH. Environment variables such
as LLAMA_SERVER and LLAMA_MODEL still override this file when MyTube runs.

Options:
  --llama-server PATH      llama.cpp server executable
  --llama-model PATH       GGUF model file
  --translator-model NAME  Model alias exposed by llama.cpp
  --whisper-cli PATH       whisper.cpp CLI executable
  --whisper-model PATH     whisper.cpp model file
  --ffmpeg PATH            ffmpeg executable
  --curl PATH              curl executable
  --translator-endpoints ROUTES
                           Ordered translation routes, tried until one is
                           available: comma-separated "local" (managed
                           llama.cpp) or NAME|BASE_URL[|MODEL] for an
                           OpenAI-compatible server. An empty value restores
                           the local-only default. Example:
                           'spark|http://dgx-spark:30000/v1|qwen38,local'
  --show                   Print the current configuration without changing it
`

const modelHelp = `Usage: mytube model <command>

Commands:
  install [qwen3.8-27b-q5]  Download, verify, and configure a managed GGUF
`

const modelInstallHelp = `Usage: mytube model install [qwen3.8-27b-q5]

Downloads a revision-pinned GGUF into:
  ${XDG_DATA_HOME:-$HOME/.local/share}/mytube/models

Interrupted downloads are kept as .partial files and resume on the next run.
The completed file is activated only after its size and SHA-256 are verified.
`

type dependencies struct {
	Executable       func() (string, error)
	WorkingDirectory func() (string, error)
	HomeDirectory    func() (string, error)
	Browse           func(context.Context, installlayout.Layout, browse.LibraryPaths, io.Writer, io.Writer) error
	LookPath         func(string) (string, error)
	RuntimePaths     func() (runtimeconfig.Paths, error)
	InstallModel     func(context.Context, models.Spec, string, io.Writer) (string, error)
}

func run(ctx context.Context, args []string, stdout, stderr io.Writer, deps dependencies) int {
	top := flag.NewFlagSet("mytube", flag.ContinueOnError)
	top.SetOutput(stderr)
	top.Usage = func() { fmt.Fprint(stdout, topLevelHelp) }
	if err := top.Parse(args); err != nil {
		if errors.Is(err, flag.ErrHelp) {
			return 0
		}
		return 2
	}

	positional := top.Args()
	if len(positional) == 0 {
		top.Usage()
		return 0
	}
	switch positional[0] {
	case "help":
		if len(positional) != 1 {
			fmt.Fprintln(stderr, "mytube help: unexpected arguments")
			return 2
		}
		top.Usage()
		return 0
	case "browse":
		return runBrowse(ctx, positional[1:], stdout, stderr, deps)
	case "configure":
		return runConfigure(positional[1:], stdout, stderr, deps)
	case "model":
		return runModel(ctx, positional[1:], stdout, stderr, deps)
	default:
		fmt.Fprintf(stderr, "mytube: unknown command %q\n", positional[0])
		return 2
	}
}

func runConfigure(args []string, stdout, stderr io.Writer, deps dependencies) int {
	command := flag.NewFlagSet("mytube configure", flag.ContinueOnError)
	command.SetOutput(stderr)
	command.Usage = func() { fmt.Fprint(stdout, configureHelp) }
	llamaServer := command.String("llama-server", "", "llama.cpp server executable")
	llamaModel := command.String("llama-model", "", "GGUF model file")
	translatorModel := command.String("translator-model", "", "llama.cpp model alias")
	whisperCLI := command.String("whisper-cli", "", "whisper.cpp CLI executable")
	whisperModel := command.String("whisper-model", "", "whisper.cpp model file")
	ffmpeg := command.String("ffmpeg", "", "ffmpeg executable")
	curl := command.String("curl", "", "curl executable")
	translatorEndpoints := command.String("translator-endpoints", "", "ordered translation routes")
	show := command.Bool("show", false, "print current configuration")
	if err := command.Parse(args); err != nil {
		if errors.Is(err, flag.ErrHelp) {
			return 0
		}
		return 2
	}
	if command.NArg() != 0 {
		fmt.Fprintln(stderr, "mytube configure: unexpected arguments")
		return 2
	}
	paths, err := deps.RuntimePaths()
	if err != nil {
		fmt.Fprintf(stderr, "mytube configure: resolve user paths: %v\n", err)
		return 1
	}
	config, err := runtimeconfig.Load(paths.ConfigFile)
	if err != nil {
		fmt.Fprintf(stderr, "mytube configure: %v\n", err)
		return 1
	}
	if *show {
		if len(args) != 1 {
			fmt.Fprintln(stderr, "mytube configure: --show cannot be combined with path options")
			return 2
		}
		printRuntimeConfig(stdout, paths.ConfigFile, config)
		return 0
	}

	cwd, err := deps.WorkingDirectory()
	if err != nil {
		fmt.Fprintf(stderr, "mytube configure: get working directory: %v\n", err)
		return 1
	}
	visited := make(map[string]bool)
	command.Visit(func(value *flag.Flag) { visited[value.Name] = true })
	type pathOption struct {
		name        string
		input       string
		destination *string
		executable  bool
	}
	for _, option := range []pathOption{
		{"llama-server", *llamaServer, &config.LlamaServer, true},
		{"llama-model", *llamaModel, &config.LlamaModel, false},
		{"whisper-cli", *whisperCLI, &config.WhisperCLI, true},
		{"whisper-model", *whisperModel, &config.WhisperModel, false},
		{"ffmpeg", *ffmpeg, &config.FFmpeg, true},
		{"curl", *curl, &config.Curl, true},
	} {
		if !visited[option.name] {
			continue
		}
		resolved, resolveErr := validateConfiguredPath(option.input, cwd, option.executable)
		if resolveErr != nil {
			fmt.Fprintf(stderr, "mytube configure: --%s: %v\n", option.name, resolveErr)
			return 1
		}
		*option.destination = resolved
	}
	if visited["translator-model"] {
		if strings.TrimSpace(*translatorModel) == "" {
			fmt.Fprintln(stderr, "mytube configure: --translator-model must not be empty")
			return 1
		}
		config.TranslatorModel = *translatorModel
	}
	if visited["translator-endpoints"] {
		endpoints, parseErr := runtimeconfig.ParseTranslatorEndpoints(*translatorEndpoints)
		if parseErr != nil {
			fmt.Fprintf(stderr, "mytube configure: --translator-endpoints: %v\n", parseErr)
			return 1
		}
		config.TranslatorEndpoints = endpoints
	}

	discoverExecutable := func(destination *string, commandName string) {
		if *destination != "" {
			return
		}
		if path, lookErr := deps.LookPath(commandName); lookErr == nil {
			if absolute, absoluteErr := filepath.Abs(path); absoluteErr == nil {
				*destination = absolute
			}
		}
	}
	discoverExecutable(&config.LlamaServer, "llama-server")
	discoverExecutable(&config.WhisperCLI, "whisper-cli")
	discoverExecutable(&config.FFmpeg, "ffmpeg")
	discoverExecutable(&config.Curl, "curl")
	if config.LlamaModel == "" {
		if spec, ok := models.Lookup(models.DefaultModelID); ok {
			managed := filepath.Join(paths.ModelsDir, spec.Filename)
			if info, statErr := os.Stat(managed); statErr == nil && info.Mode().IsRegular() {
				config.LlamaModel = managed
				config.TranslatorModel = spec.TranslatorModel
			}
		}
	}
	if err := runtimeconfig.Save(paths.ConfigFile, config); err != nil {
		fmt.Fprintf(stderr, "mytube configure: save config: %v\n", err)
		return 1
	}
	printRuntimeConfig(stdout, paths.ConfigFile, config)
	if config.LlamaServer == "" {
		fmt.Fprintln(stdout, "llama-server is not configured; run `make bootstrap` or pass --llama-server.")
	}
	if config.LlamaModel == "" {
		fmt.Fprintln(stdout, "No GGUF is configured; run `mytube model install` or pass --llama-model.")
	}
	return 0
}

func runModel(ctx context.Context, args []string, stdout, stderr io.Writer, deps dependencies) int {
	if len(args) == 0 {
		fmt.Fprint(stdout, modelHelp)
		return 0
	}
	switch args[0] {
	case "help", "--help", "-h":
		if len(args) != 1 {
			fmt.Fprintln(stderr, "mytube model: unexpected arguments")
			return 2
		}
		fmt.Fprint(stdout, modelHelp)
		return 0
	case "install":
		return runModelInstall(ctx, args[1:], stdout, stderr, deps)
	default:
		fmt.Fprintf(stderr, "mytube model: unknown command %q\n", args[0])
		return 2
	}
}

func runModelInstall(ctx context.Context, args []string, stdout, stderr io.Writer, deps dependencies) int {
	command := flag.NewFlagSet("mytube model install", flag.ContinueOnError)
	command.SetOutput(stderr)
	command.Usage = func() { fmt.Fprint(stdout, modelInstallHelp) }
	if err := command.Parse(args); err != nil {
		if errors.Is(err, flag.ErrHelp) {
			return 0
		}
		return 2
	}
	if command.NArg() > 1 {
		fmt.Fprintln(stderr, "mytube model install: expected at most one model id")
		return 2
	}
	id := models.DefaultModelID
	if command.NArg() == 1 {
		id = command.Arg(0)
	}
	spec, ok := models.Lookup(id)
	if !ok {
		fmt.Fprintf(stderr, "mytube model install: unknown model %q; available: %s\n", id, models.DefaultModelID)
		return 2
	}
	paths, err := deps.RuntimePaths()
	if err != nil {
		fmt.Fprintf(stderr, "mytube model install: resolve user paths: %v\n", err)
		return 1
	}
	config, err := runtimeconfig.Load(paths.ConfigFile)
	if err != nil {
		fmt.Fprintf(stderr, "mytube model install: %v\n", err)
		return 1
	}
	if config.LlamaServer == "" {
		config.LlamaServer, err = deps.LookPath("llama-server")
		if err != nil {
			fmt.Fprintln(stderr, "mytube model install: llama-server is unavailable; run `INSTALL_SYSTEM_DEPS=1 make bootstrap` or `mytube configure --llama-server PATH` first")
			return 1
		}
		config.LlamaServer, err = filepath.Abs(config.LlamaServer)
		if err != nil {
			fmt.Fprintf(stderr, "mytube model install: resolve llama-server: %v\n", err)
			return 1
		}
	}
	if _, err := validateConfiguredPath(config.LlamaServer, "", true); err != nil {
		fmt.Fprintf(stderr, "mytube model install: configured llama-server: %v\n", err)
		return 1
	}
	modelPath, err := deps.InstallModel(ctx, spec, paths.ModelsDir, stdout)
	if err != nil {
		fmt.Fprintf(stderr, "mytube model install: %v\n", err)
		return 1
	}
	config.LlamaModel = modelPath
	config.TranslatorModel = spec.TranslatorModel
	if err := runtimeconfig.Save(paths.ConfigFile, config); err != nil {
		fmt.Fprintf(stderr, "mytube model install: model installed, but save config failed: %v\n", err)
		return 1
	}
	fmt.Fprintf(stdout, "Configured %s in %s\n", spec.TranslatorModel, paths.ConfigFile)
	return 0
}

func validateConfiguredPath(input, cwd string, executable bool) (string, error) {
	if input == "" {
		return "", errors.New("path must not be empty")
	}
	path := input
	if !filepath.IsAbs(path) {
		path = filepath.Join(cwd, path)
	}
	path = filepath.Clean(path)
	info, err := os.Stat(path)
	if err != nil {
		return "", err
	}
	if !info.Mode().IsRegular() {
		return "", fmt.Errorf("%q is not a regular file", path)
	}
	if executable && info.Mode().Perm()&0o111 == 0 {
		return "", fmt.Errorf("%q is not executable", path)
	}
	return path, nil
}

func printRuntimeConfig(output io.Writer, path string, config runtimeconfig.Config) {
	fmt.Fprintf(output, "Configuration: %s\n", path)
	for _, value := range []struct{ name, path string }{
		{"LLAMA_SERVER", config.LlamaServer},
		{"LLAMA_MODEL", config.LlamaModel},
		{"TRANSLATOR_MODEL", config.TranslatorModel},
		{"WHISPER_CLI", config.WhisperCLI},
		{"WHISPER_MODEL", config.WhisperModel},
		{"FFMPEG", config.FFmpeg},
		{"CURL", config.Curl},
		{"TRANSLATOR_ENDPOINTS", runtimeconfig.FormatTranslatorEndpoints(config.TranslatorEndpoints)},
	} {
		shown := value.path
		if shown == "" {
			shown = "(not configured)"
		}
		fmt.Fprintf(output, "  %s=%s\n", value.name, shown)
	}
}

func runBrowse(ctx context.Context, args []string, stdout, stderr io.Writer, deps dependencies) int {
	command := flag.NewFlagSet("mytube browse", flag.ContinueOnError)
	command.SetOutput(stderr)
	command.Usage = func() { fmt.Fprint(stdout, browseHelp) }
	if err := command.Parse(args); err != nil {
		if errors.Is(err, flag.ErrHelp) {
			return 0
		}
		return 2
	}
	if command.NArg() > 1 {
		fmt.Fprintln(stderr, "mytube browse: expected at most one library path")
		return 2
	}

	executable, err := deps.Executable()
	if err != nil {
		fmt.Fprintf(stderr, "mytube: locate executable: %v\n", err)
		return 1
	}
	executable, err = filepath.EvalSymlinks(executable)
	if err != nil {
		fmt.Fprintf(stderr, "mytube: resolve executable: %v\n", err)
		return 1
	}
	layout, err := installlayout.Load(executable)
	if err != nil {
		fmt.Fprintf(stderr, "mytube: %v\nrerun `make install` to install the MyTube runtime\n", err)
		return 1
	}
	cwd, err := deps.WorkingDirectory()
	if err != nil {
		fmt.Fprintf(stderr, "mytube: get working directory: %v\n", err)
		return 1
	}
	home, err := deps.HomeDirectory()
	if err != nil {
		fmt.Fprintf(stderr, "mytube: get home directory: %v\n", err)
		return 1
	}
	input := ""
	if command.NArg() == 1 {
		input = command.Arg(0)
	}
	paths, err := browse.ResolveLibrary(input, cwd, home)
	if err != nil {
		fmt.Fprintf(stderr, "mytube browse: %v\n", err)
		return 1
	}
	if err := deps.Browse(ctx, layout, paths, stdout, stderr); err != nil {
		fmt.Fprintf(stderr, "mytube browse: %v\n", err)
		return browse.ExitCode(err)
	}
	return 0
}

func productionDependencies() dependencies {
	return dependencies{
		Executable:       os.Executable,
		WorkingDirectory: os.Getwd,
		HomeDirectory:    os.UserHomeDir,
		LookPath:         exec.LookPath,
		RuntimePaths: func() (runtimeconfig.Paths, error) {
			home, err := os.UserHomeDir()
			if err != nil {
				return runtimeconfig.Paths{}, err
			}
			return runtimeconfig.ResolvePaths(home, os.LookupEnv)
		},
		InstallModel: models.DefaultInstaller().Install,
		Browse: func(ctx context.Context, layout installlayout.Layout, paths browse.LibraryPaths, stdout, stderr io.Writer) error {
			signals := make(chan os.Signal, 1)
			signal.Notify(signals, os.Interrupt, syscall.SIGTERM)
			defer signal.Stop(signals)
			home, err := os.UserHomeDir()
			if err != nil {
				return fmt.Errorf("resolve runtime configuration: %w", err)
			}
			configPaths, err := runtimeconfig.ResolvePaths(home, os.LookupEnv)
			if err != nil {
				return fmt.Errorf("resolve runtime configuration: %w", err)
			}
			config, err := runtimeconfig.Load(configPaths.ConfigFile)
			if err != nil {
				return err
			}
			runtime := browse.DefaultRuntime(stdout, stderr, signals)
			runtime.Environ = runtimeconfig.ApplyEnvironment(config, runtime.Environ)
			return browse.Run(ctx, browse.Options{Layout: layout, Paths: paths}, runtime)
		},
	}
}

func main() {
	os.Exit(run(context.Background(), os.Args[1:], os.Stdout, os.Stderr, productionDependencies()))
}

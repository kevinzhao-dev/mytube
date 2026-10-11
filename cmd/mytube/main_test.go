package main

import (
	"bytes"
	"context"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"reflect"
	"strings"
	"testing"

	"mytube/internal/browse"
	"mytube/internal/installlayout"
	"mytube/internal/models"
	"mytube/internal/runtimeconfig"
)

const wantTopLevelHelp = `Usage: mytube <command> [options]

Commands:
  browse [path]       Open the MyTube Browser for a library
  configure [options] Configure local inference runtime paths
  model install [id]  Download, verify, and configure a managed GGUF
  help                Show this help

Use "mytube <command> --help" for command options.
`

const wantBrowseHelp = `Usage: mytube browse [path]

Open the MyTube Browser for a library.
If path is omitted, ~/Downloads is used.
`

func TestRunTopLevelHelpDoesNotRequireInstalledManifest(t *testing.T) {
	for _, args := range [][]string{{"--help"}, {"help"}} {
		t.Run(strings.Join(args, "_"), func(t *testing.T) {
			stdout := &bytes.Buffer{}
			stderr := &bytes.Buffer{}
			code := run(context.Background(), args, stdout, stderr, dependencies{
				Executable: func() (string, error) {
					t.Fatal("Executable() called for top-level help")
					return "", nil
				},
			})
			if code != 0 {
				t.Fatalf("run() = %d, want 0", code)
			}
			if got := stdout.String(); got != wantTopLevelHelp {
				t.Fatalf("stdout = %q, want %q", got, wantTopLevelHelp)
			}
			if got := stderr.String(); got != "" {
				t.Fatalf("stderr = %q, want empty", got)
			}
		})
	}
}

func TestRunBrowseHelpDoesNotRequireInstalledManifest(t *testing.T) {
	stdout := &bytes.Buffer{}
	stderr := &bytes.Buffer{}
	code := run(context.Background(), []string{"browse", "--help"}, stdout, stderr, dependencies{
		Executable: func() (string, error) {
			t.Fatal("Executable() called for browse help")
			return "", nil
		},
	})
	if code != 0 {
		t.Fatalf("run() = %d, want 0", code)
	}
	if got := stdout.String(); got != wantBrowseHelp {
		t.Fatalf("stdout = %q, want %q", got, wantBrowseHelp)
	}
	if got := stderr.String(); got != "" {
		t.Fatalf("stderr = %q, want empty", got)
	}
}

func TestRunModelInstallHelpDoesNotRequireRuntimeOrNetwork(t *testing.T) {
	stdout := &bytes.Buffer{}
	stderr := &bytes.Buffer{}
	code := run(context.Background(), []string{"model", "install", "--help"}, stdout, stderr, dependencies{})
	if code != 0 {
		t.Fatalf("run() = %d, want 0", code)
	}
	if got := stdout.String(); !strings.Contains(got, "mytube model install") || !strings.Contains(got, "SHA-256") {
		t.Fatalf("stdout = %q, want model install help", got)
	}
	if got := stderr.String(); got != "" {
		t.Fatalf("stderr = %q, want empty", got)
	}
}

func TestRunConfigurePersistsExplicitPortablePaths(t *testing.T) {
	root := t.TempDir()
	configPath := filepath.Join(root, "config", "mytube", "config.json")
	modelsDir := filepath.Join(root, "data", "mytube", "models")
	llamaServer := filepath.Join(root, "bin", "llama-server")
	llamaModel := filepath.Join(root, "custom", "model.gguf")
	for _, path := range []string{llamaServer, llamaModel} {
		if err := os.MkdirAll(filepath.Dir(path), 0o755); err != nil {
			t.Fatal(err)
		}
		if err := os.WriteFile(path, []byte("fixture"), 0o755); err != nil {
			t.Fatal(err)
		}
	}
	stdout := &bytes.Buffer{}
	stderr := &bytes.Buffer{}
	code := run(context.Background(), []string{
		"configure",
		"--llama-server", llamaServer,
		"--llama-model", llamaModel,
		"--translator-model", "custom-local",
		"--translator-endpoints", "spark|http://dgx-spark:30000/v1|qwen38,local",
	}, stdout, stderr, dependencies{
		WorkingDirectory: func() (string, error) { return root, nil },
		RuntimePaths: func() (runtimeconfig.Paths, error) {
			return runtimeconfig.Paths{ConfigFile: configPath, ModelsDir: modelsDir}, nil
		},
		LookPath: func(string) (string, error) { return "", os.ErrNotExist },
	})
	if code != 0 {
		t.Fatalf("run() = %d, stderr = %q", code, stderr.String())
	}
	config, err := runtimeconfig.Load(configPath)
	if err != nil {
		t.Fatal(err)
	}
	if config.LlamaServer != llamaServer || config.LlamaModel != llamaModel || config.TranslatorModel != "custom-local" {
		t.Fatalf("saved config = %#v", config)
	}
	if want := []runtimeconfig.TranslatorEndpoint{
		{Name: "spark", BaseURL: "http://dgx-spark:30000/v1", Model: "qwen38"},
		{Name: runtimeconfig.LocalEndpointName},
	}; !reflect.DeepEqual(config.TranslatorEndpoints, want) {
		t.Fatalf("saved endpoints = %#v, want %#v", config.TranslatorEndpoints, want)
	}
	if got := stdout.String(); !strings.Contains(got, configPath) || !strings.Contains(got, "custom-local") ||
		!strings.Contains(got, "TRANSLATOR_ENDPOINTS=spark|http://dgx-spark:30000/v1|qwen38,local") {
		t.Fatalf("stdout = %q", got)
	}
}

func TestRunModelInstallConfiguresVerifiedManagedModel(t *testing.T) {
	root := t.TempDir()
	configPath := filepath.Join(root, "config", "config.json")
	modelsDir := filepath.Join(root, "models")
	llamaServer := filepath.Join(root, "bin", "llama-server")
	if err := os.MkdirAll(filepath.Dir(llamaServer), 0o755); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(llamaServer, []byte("fixture"), 0o755); err != nil {
		t.Fatal(err)
	}
	installCalls := 0
	stdout := &bytes.Buffer{}
	stderr := &bytes.Buffer{}
	code := run(context.Background(), []string{"model", "install"}, stdout, stderr, dependencies{
		RuntimePaths: func() (runtimeconfig.Paths, error) {
			return runtimeconfig.Paths{ConfigFile: configPath, ModelsDir: modelsDir}, nil
		},
		LookPath: func(name string) (string, error) {
			if name != "llama-server" {
				t.Fatalf("LookPath(%q)", name)
			}
			return llamaServer, nil
		},
		InstallModel: func(_ context.Context, spec models.Spec, destination string, _ io.Writer) (string, error) {
			installCalls++
			if spec.ID != models.DefaultModelID || destination != modelsDir {
				t.Fatalf("InstallModel(%q, %q)", spec.ID, destination)
			}
			if err := os.MkdirAll(destination, 0o755); err != nil {
				return "", err
			}
			path := filepath.Join(destination, spec.Filename)
			if err := os.WriteFile(path, []byte("verified fixture"), 0o644); err != nil {
				return "", err
			}
			return path, nil
		},
	})
	if code != 0 {
		t.Fatalf("run() = %d, stderr = %q", code, stderr.String())
	}
	if installCalls != 1 {
		t.Fatalf("InstallModel calls = %d, want 1", installCalls)
	}
	config, err := runtimeconfig.Load(configPath)
	if err != nil {
		t.Fatal(err)
	}
	spec, _ := models.Lookup(models.DefaultModelID)
	if config.LlamaServer != llamaServer ||
		config.LlamaModel != filepath.Join(modelsDir, spec.Filename) ||
		config.TranslatorModel != spec.TranslatorModel {
		t.Fatalf("saved config = %#v", config)
	}
}

func TestRunBrowseDefaultsToValidatedDownloadsLibrary(t *testing.T) {
	fixture := makeCommandFixture(t)
	home := t.TempDir()
	downloads := filepath.Join(home, "Downloads")
	if err := os.Mkdir(downloads, 0o755); err != nil {
		t.Fatal(err)
	}
	called := 0
	deps := fixture.dependencies(t, "/unused", home, func(_ context.Context, layout installlayout.Layout, paths browse.LibraryPaths, _, _ io.Writer) error {
		called++
		if layout != fixture.layout {
			t.Fatalf("Browse() layout = %#v, want validated %#v", layout, fixture.layout)
		}
		wantPaths(t, paths, downloads)
		return nil
	})

	code := run(context.Background(), []string{"browse"}, io.Discard, io.Discard, deps)

	if code != 0 {
		t.Fatalf("run() = %d, want 0", code)
	}
	if called != 1 {
		t.Fatalf("Browse() calls = %d, want 1", called)
	}
}

func TestRunBrowseResolvesRelativeLibraryToAbsolutePath(t *testing.T) {
	fixture := makeCommandFixture(t)
	cwd := t.TempDir()
	library := filepath.Join(cwd, "relative", "path")
	if err := os.MkdirAll(library, 0o755); err != nil {
		t.Fatal(err)
	}
	called := 0
	deps := fixture.dependencies(t, cwd, "/unused", func(_ context.Context, layout installlayout.Layout, paths browse.LibraryPaths, _, _ io.Writer) error {
		called++
		if layout != fixture.layout {
			t.Fatalf("Browse() layout = %#v, want validated %#v", layout, fixture.layout)
		}
		wantPaths(t, paths, library)
		return nil
	})

	code := run(context.Background(), []string{"browse", "relative/path"}, io.Discard, io.Discard, deps)

	if code != 0 {
		t.Fatalf("run() = %d, want 0", code)
	}
	if called != 1 {
		t.Fatalf("Browse() calls = %d, want 1", called)
	}
}

func TestRunRejectsExtraBrowseArgumentsWithoutDispatch(t *testing.T) {
	called := false
	stderr := &bytes.Buffer{}
	code := run(context.Background(), []string{"browse", "one", "two"}, io.Discard, stderr, dependencies{
		Browse: func(context.Context, installlayout.Layout, browse.LibraryPaths, io.Writer, io.Writer) error {
			called = true
			return nil
		},
	})
	if code != 2 {
		t.Fatalf("run() = %d, want 2", code)
	}
	if called {
		t.Fatal("Browse() called for extra arguments")
	}
	if got := stderr.String(); !strings.Contains(got, "at most one") {
		t.Fatalf("stderr = %q, want argument-count error", got)
	}
}

func TestRunRejectsUnknownCommandWithoutDispatch(t *testing.T) {
	called := false
	stderr := &bytes.Buffer{}
	code := run(context.Background(), []string{"unknown"}, io.Discard, stderr, dependencies{
		Browse: func(context.Context, installlayout.Layout, browse.LibraryPaths, io.Writer, io.Writer) error {
			called = true
			return nil
		},
	})
	if code != 2 {
		t.Fatalf("run() = %d, want 2", code)
	}
	if called {
		t.Fatal("Browse() called for unknown command")
	}
	if got := stderr.String(); !strings.Contains(got, `unknown command "unknown"`) {
		t.Fatalf("stderr = %q, want unknown-command error", got)
	}
}

func TestRunMissingManifestSuggestsReinstallWithoutDispatch(t *testing.T) {
	executable := filepath.Join(t.TempDir(), "mytube")
	if err := os.WriteFile(executable, []byte("fixture"), 0o755); err != nil {
		t.Fatal(err)
	}
	called := false
	stderr := &bytes.Buffer{}
	code := run(context.Background(), []string{"browse"}, io.Discard, stderr, dependencies{
		Executable: func() (string, error) { return executable, nil },
		Browse: func(context.Context, installlayout.Layout, browse.LibraryPaths, io.Writer, io.Writer) error {
			called = true
			return nil
		},
	})
	if code != 1 {
		t.Fatalf("run() = %d, want 1", code)
	}
	if called {
		t.Fatal("Browse() called without a runtime manifest")
	}
	if got := stderr.String(); !strings.Contains(got, "make install") {
		t.Fatalf("stderr = %q, want make install hint", got)
	}
}

type commandFixture struct {
	executableLink string
	layout         installlayout.Layout
}

func makeCommandFixture(t *testing.T) commandFixture {
	t.Helper()
	prefix := t.TempDir()
	realExecutable := filepath.Join(prefix, "libexec", "mytube-real")
	executableLink := filepath.Join(prefix, "bin", "mytube")
	layout := installlayout.Layout{
		SchemaVersion:     2,
		BrowserEntrypoint: filepath.Join(prefix, "libexec", "mytube", "browser", "src", "server", "server.mjs"),
		BrowserDist:       filepath.Join(prefix, "share", "mytube", "web"),
		Player:            filepath.Join(prefix, "bin", "pp"),
		Translator:        filepath.Join(prefix, "libexec", "mytube", "video-translator"),
		TranslatorRunner:  filepath.Join(prefix, "libexec", "mytube", "translator", "run.sh"),
	}
	for _, path := range []string{
		realExecutable,
		layout.BrowserEntrypoint,
		filepath.Join(layout.BrowserDist, "index.html"),
		layout.Player,
		layout.Translator,
		layout.TranslatorRunner,
	} {
		if err := os.MkdirAll(filepath.Dir(path), 0o755); err != nil {
			t.Fatal(err)
		}
		if err := os.WriteFile(path, []byte("fixture"), 0o755); err != nil {
			t.Fatal(err)
		}
	}
	if err := os.MkdirAll(filepath.Dir(executableLink), 0o755); err != nil {
		t.Fatal(err)
	}
	if err := os.Symlink(realExecutable, executableLink); err != nil {
		t.Fatal(err)
	}
	manifest := fmt.Sprintf(
		`{"schemaVersion":2,"browserEntrypoint":%q,"browserDist":%q,"player":%q,"translator":%q,"translatorRunner":%q}`,
		layout.BrowserEntrypoint,
		layout.BrowserDist,
		layout.Player,
		layout.Translator,
		layout.TranslatorRunner,
	)
	if err := os.WriteFile(installlayout.ManifestPath(realExecutable), []byte(manifest), 0o644); err != nil {
		t.Fatal(err)
	}
	return commandFixture{executableLink: executableLink, layout: layout}
}

func (fixture commandFixture) dependencies(t *testing.T, cwd, home string, browseFn func(context.Context, installlayout.Layout, browse.LibraryPaths, io.Writer, io.Writer) error) dependencies {
	t.Helper()
	return dependencies{
		Executable:       func() (string, error) { return fixture.executableLink, nil },
		WorkingDirectory: func() (string, error) { return cwd, nil },
		HomeDirectory:    func() (string, error) { return home, nil },
		Browse:           browseFn,
	}
}

func wantPaths(t *testing.T, got browse.LibraryPaths, root string) {
	t.Helper()
	state := filepath.Join(root, ".mytube")
	want := browse.LibraryPaths{
		Root:          root,
		StateDir:      state,
		IndexPath:     filepath.Join(state, "index.json"),
		UserStatePath: filepath.Join(state, "user-state.json"),
		ThumbnailDir:  filepath.Join(state, "thumbnails"),
	}
	if got != want {
		t.Fatalf("Browse() paths = %#v, want %#v", got, want)
	}
}

package browse

import (
	"bytes"
	"context"
	"errors"
	"fmt"
	"io"
	"net"
	"net/http"
	"os"
	"os/exec"
	"path/filepath"
	"reflect"
	"strconv"
	"strings"
	"sync"
	"syscall"
	"testing"
	"time"

	"mytube/internal/installlayout"
)

func TestBuildLaunchSpecUsesExactBrowserInvocationAndEnvironment(t *testing.T) {
	listenerFile, err := os.Open(os.DevNull)
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { _ = listenerFile.Close() })
	options := Options{
		Layout: installlayout.Layout{
			SchemaVersion:     2,
			BrowserEntrypoint: "/prefix/libexec/mytube/browser/src/server/server.mjs",
			BrowserDist:       "/prefix/share/mytube/web",
			Player:            "/prefix/bin/pp",
			Translator:        "/prefix/libexec/mytube/video-translator",
			TranslatorRunner:  "/prefix/libexec/mytube/translator/run.sh",
		},
		Paths: LibraryPaths{
			Root:          "/library",
			StateDir:      "/library/.mytube",
			IndexPath:     "/library/.mytube/index.json",
			UserStatePath: "/library/.mytube/user-state.json",
			ThumbnailDir:  "/library/.mytube/thumbnails",
		},
		Host:           "127.0.0.1",
		Port:           5174,
		StartupTimeout: 10 * time.Second,
		launchNonce:    "launch-nonce",
		listenerFile:   listenerFile,
	}
	inherited := []string{
		"PATH=/usr/local/bin:/usr/bin",
		"VIDEO_BROWSER_ROOT=/wrong",
		"VIDEO_BROWSER_INDEX_PATH=/wrong/index.json",
		"VIDEO_BROWSER_USER_STATE_PATH=/wrong/user-state.json",
		"VIDEO_BROWSER_THUMBNAIL_DIR=/wrong/thumbnails",
		"VIDEO_BROWSER_DIST_DIR=/wrong/dist",
		"VIDEO_BROWSER_PLAYER=/wrong/player",
		"VIDEO_BROWSER_TRANSLATOR=/wrong/video-translator",
		"VIDEO_BROWSER_TRANSLATOR_RUNNER=/wrong/translator/run.sh",
		"VIDEO_TRANSLATOR_BIN=/wrong/video-translator",
		"VIDEO_BROWSER_HOST=0.0.0.0",
		"VIDEO_BROWSER_PORT=9999",
		"VIDEO_BROWSER_LISTEN_FD=99",
		"VIDEO_BROWSER_LAUNCH_NONCE=wrong-nonce",
		"VIDEO_BROWSER_UNRELATED=preserved",
		"LANG=en_US.UTF-8",
	}
	stdout := &bytes.Buffer{}
	stderr := &bytes.Buffer{}

	got := BuildLaunchSpec(options, "/usr/local/bin/node", inherited, stdout, stderr)

	if got.Program != "/usr/local/bin/node" {
		t.Fatalf("Program = %q, want /usr/local/bin/node", got.Program)
	}
	if want := []string{"/prefix/libexec/mytube/browser/src/server/server.mjs"}; !reflect.DeepEqual(got.Args, want) {
		t.Fatalf("Args = %#v, want %#v", got.Args, want)
	}
	wantEnv := []string{
		"PATH=/usr/local/bin:/usr/bin",
		"VIDEO_BROWSER_UNRELATED=preserved",
		"LANG=en_US.UTF-8",
		"VIDEO_BROWSER_ROOT=/library",
		"VIDEO_BROWSER_INDEX_PATH=/library/.mytube/index.json",
		"VIDEO_BROWSER_USER_STATE_PATH=/library/.mytube/user-state.json",
		"VIDEO_BROWSER_THUMBNAIL_DIR=/library/.mytube/thumbnails",
		"VIDEO_BROWSER_DIST_DIR=/prefix/share/mytube/web",
		"VIDEO_BROWSER_PLAYER=/prefix/bin/pp",
		"VIDEO_BROWSER_TRANSLATOR=/prefix/libexec/mytube/video-translator",
		"VIDEO_BROWSER_TRANSLATOR_RUNNER=/prefix/libexec/mytube/translator/run.sh",
		"VIDEO_TRANSLATOR_BIN=/prefix/libexec/mytube/video-translator",
		"VIDEO_BROWSER_HOST=127.0.0.1",
		"VIDEO_BROWSER_PORT=5174",
		"VIDEO_BROWSER_LISTEN_FD=3",
		"VIDEO_BROWSER_LAUNCH_NONCE=launch-nonce",
	}
	if !reflect.DeepEqual(got.Env, wantEnv) {
		t.Fatalf("Env = %#v, want %#v", got.Env, wantEnv)
	}
	if got.Dir != "/prefix/libexec/mytube" {
		t.Fatalf("Dir = %q, want /prefix/libexec/mytube", got.Dir)
	}
	if got.Stdout != stdout || got.Stderr != stderr {
		t.Fatalf("writers = (%p, %p), want (%p, %p)", got.Stdout, got.Stderr, stdout, stderr)
	}
	if want := []*os.File{listenerFile}; !reflect.DeepEqual(got.ExtraFiles, want) {
		t.Fatalf("ExtraFiles = %#v, want %#v", got.ExtraFiles, want)
	}
}

func TestRunUsesReservedListenerPort(t *testing.T) {
	process := newFakeProcess()
	runtime := testRuntime(process)
	listenerFile, err := os.Open(os.DevNull)
	if err != nil {
		t.Fatal(err)
	}
	runtime.ReserveListener = func(host string, startPort int) (*listenerReservation, error) {
		if host != "127.0.0.1" || startPort != 5174 {
			t.Fatalf("ReserveListener() = (%q, %d), want (127.0.0.1, 5174)", host, startPort)
		}
		return &listenerReservation{port: 5176, file: listenerFile}, nil
	}
	var launchSpec LaunchSpec
	runtime.Start = func(spec LaunchSpec) (Process, error) {
		launchSpec = spec
		if _, err := listenerFile.Stat(); err != nil {
			t.Fatalf("listener was closed before Start(): %v", err)
		}
		return process, nil
	}
	var healthURL string
	runtime.Health = func(_ context.Context, url, _ string) error {
		healthURL = url
		return nil
	}
	var openedURL string
	runtime.OpenURL = func(_ context.Context, url string) error {
		openedURL = url
		process.finish(nil)
		return nil
	}

	err = Run(context.Background(), testOptions(t), runtime)

	if err != nil {
		t.Fatalf("Run() error = %v", err)
	}
	if !containsString(launchSpec.Env, "VIDEO_BROWSER_PORT=5176") {
		t.Fatalf("launch environment = %#v, want selected port", launchSpec.Env)
	}
	if want := []*os.File{listenerFile}; !reflect.DeepEqual(launchSpec.ExtraFiles, want) {
		t.Fatalf("ExtraFiles = %#v, want %#v", launchSpec.ExtraFiles, want)
	}
	if healthURL != "http://127.0.0.1:5176/api/health" {
		t.Fatalf("Health() URL = %q, want selected port health URL", healthURL)
	}
	if openedURL != "http://127.0.0.1:5176" {
		t.Fatalf("OpenURL() URL = %q, want selected port URL", openedURL)
	}
	assertFileClosed(t, listenerFile)
}

func TestRunClosesReservedListenerOnLaunchFailure(t *testing.T) {
	runtime := testRuntime(newFakeProcess())
	listenerFile, err := os.Open(os.DevNull)
	if err != nil {
		t.Fatal(err)
	}
	runtime.ReserveListener = func(string, int) (*listenerReservation, error) {
		return &listenerReservation{port: 5174, file: listenerFile}, nil
	}
	runtime.Start = func(LaunchSpec) (Process, error) {
		return nil, errors.New("fork unavailable")
	}

	err = Run(context.Background(), testOptions(t), runtime)

	if err == nil || !strings.Contains(err.Error(), "fork unavailable") {
		t.Fatalf("Run() error = %v, want launch failure", err)
	}
	assertFileClosed(t, listenerFile)
}

func TestRunTerminatesChildWhenParentListenerCloseFails(t *testing.T) {
	process := newFakeProcess()
	process.onKill = func() { process.finish(fakeExitError{code: 9}) }
	runtime := testRuntime(process)
	listenerFile, err := os.Open(os.DevNull)
	if err != nil {
		t.Fatal(err)
	}
	if err := listenerFile.Close(); err != nil {
		t.Fatal(err)
	}
	runtime.ReserveListener = func(string, int) (*listenerReservation, error) {
		return &listenerReservation{port: 5174, file: listenerFile}, nil
	}

	err = Run(context.Background(), testOptions(t), runtime)

	if err == nil || !strings.Contains(err.Error(), "release reserved Browser listener") {
		t.Fatalf("Run() error = %v, want listener release failure", err)
	}
	if got := process.killCount(); got != 1 {
		t.Fatalf("Kill() calls = %d, want 1", got)
	}
	assertReaped(t, process)
}

func TestHealthRequiresExactLaunchNonceResponse(t *testing.T) {
	tests := []struct {
		name    string
		body    string
		wantErr bool
	}{
		{name: "matching nonce", body: `{"ok":true,"launchNonce":"expected"}`},
		{name: "unrelated healthy service", body: `{"ok":true}`, wantErr: true},
		{name: "wrong nonce", body: `{"ok":true,"launchNonce":"other"}`, wantErr: true},
		{name: "second JSON value", body: "{\"ok\":true,\"launchNonce\":\"expected\"}\n{}", wantErr: true},
	}
	for _, tt := range tests {
		t.Run(tt.name, func(t *testing.T) {
			serverURL := startTestHTTPServer(t, http.HandlerFunc(func(w http.ResponseWriter, _ *http.Request) {
				w.Header().Set("Content-Type", "application/json")
				_, _ = io.WriteString(w, tt.body)
			}))
			err := health(context.Background(), serverURL, "expected")
			if (err != nil) != tt.wantErr {
				t.Fatalf("health() error = %v, wantErr %v", err, tt.wantErr)
			}
		})
	}
}

func TestRunOccupiedPortSelectsNextAvailableListener(t *testing.T) {
	listener, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	unrelatedRequests := make(chan struct{}, 16)
	unrelatedServer := &http.Server{Handler: http.HandlerFunc(func(w http.ResponseWriter, _ *http.Request) {
		select {
		case unrelatedRequests <- struct{}{}:
		default:
		}
		w.Header().Set("Content-Type", "application/json")
		_, _ = io.WriteString(w, `{"ok":true,"launchNonce":"unrelated"}`)
	})}
	go func() { _ = unrelatedServer.Serve(listener) }()
	t.Cleanup(func() { _ = unrelatedServer.Close() })
	unrelatedURL := "http://" + listener.Addr().String()

	nodePath, err := exec.LookPath("node")
	if err != nil {
		t.Fatalf("Node is required for the browse runtime regression: %v", err)
	}
	repoRoot, err := filepath.Abs(filepath.Join("..", ".."))
	if err != nil {
		t.Fatal(err)
	}
	root := t.TempDir()
	stateDir := filepath.Join(root, ".mytube")
	distDir := filepath.Join(t.TempDir(), "web")
	if err := os.MkdirAll(distDir, 0o755); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(filepath.Join(distDir, "index.html"), []byte("<html></html>"), 0o644); err != nil {
		t.Fatal(err)
	}
	port := listener.Addr().(*net.TCPAddr).Port
	options := Options{
		Layout: installlayout.Layout{
			SchemaVersion:     1,
			BrowserEntrypoint: filepath.Join(repoRoot, "apps/web/src/server/server.mjs"),
			BrowserDist:       distDir,
			Player:            "/usr/bin/true",
		},
		Paths: LibraryPaths{
			Root: root, StateDir: stateDir, IndexPath: filepath.Join(stateDir, "index.json"),
			UserStatePath: filepath.Join(stateDir, "user-state.json"), ThumbnailDir: filepath.Join(stateDir, "thumbnails"),
		},
		Host: "127.0.0.1", Port: port, StartupTimeout: 5 * time.Second,
	}
	stdout := &lockedBuffer{}
	stderr := &lockedBuffer{}
	signals := make(chan os.Signal, 1)
	runtime := DefaultRuntime(stdout, stderr, signals)
	runtime.LookPath = func(name string) (string, error) {
		if name != "node" {
			t.Fatalf("LookPath() name = %q, want node", name)
		}
		return nodePath, nil
	}
	openedURL := ""
	runtime.OpenURL = func(_ context.Context, url string) error {
		openedURL = url
		signals <- os.Interrupt
		return nil
	}

	err = Run(context.Background(), options, runtime)

	if err == nil || ExitCode(err) != 130 {
		t.Fatalf("Run() error = %v, exit code = %d, want interrupt exit 130", err, ExitCode(err))
	}
	if openedURL == "" {
		t.Fatal("OpenURL() was not called")
	}
	_, openedPortText, splitErr := net.SplitHostPort(strings.TrimPrefix(openedURL, "http://"))
	if splitErr != nil {
		t.Fatalf("OpenURL() URL = %q: %v", openedURL, splitErr)
	}
	openedPort, err := strconv.Atoi(openedPortText)
	if err != nil {
		t.Fatal(err)
	}
	if openedPort <= port {
		t.Fatalf("OpenURL() port = %d, want a port above occupied %d", openedPort, port)
	}
	if got := stdout.String(); !strings.Contains(got, "MyTube Browser: "+openedURL+"\n") {
		t.Fatalf("stdout = %q, want selected Browser URL %q", got, openedURL)
	}
	if got := stderr.String(); strings.Contains(got, "address already in use") || strings.Contains(got, "EADDRINUSE") {
		t.Fatalf("stderr = %q, want occupied-port fallback without listen error", got)
	}
	select {
	case <-unrelatedRequests:
		t.Fatal("unrelated listener received a Browser health probe")
	default:
	}
	response, err := http.Get(unrelatedURL + "/api/health")
	if err != nil {
		t.Fatalf("unrelated listener was stopped: %v", err)
	}
	response.Body.Close()
}

func startTestHTTPServer(t *testing.T, handler http.Handler) string {
	t.Helper()
	listener, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	server := &http.Server{Handler: handler}
	go func() { _ = server.Serve(listener) }()
	t.Cleanup(func() { _ = server.Close() })
	return "http://" + listener.Addr().String()
}

func TestRunNamesNodeLookupFailureWithoutStartingAProcess(t *testing.T) {
	process := newFakeProcess()
	runtime := testRuntime(process)
	runtime.LookPath = func(name string) (string, error) {
		if name != "node" {
			t.Fatalf("LookPath() name = %q, want node", name)
		}
		return "", errors.New("not found")
	}
	started := false
	runtime.Start = func(LaunchSpec) (Process, error) {
		started = true
		return process, nil
	}

	err := Run(context.Background(), testOptions(t), runtime)

	if err == nil || !strings.Contains(err.Error(), "Node") {
		t.Fatalf("Run() error = %v, want an error naming Node", err)
	}
	if started {
		t.Fatal("Run() started a process after Node lookup failed")
	}
}

func TestRunRejectsSymlinkedStateBeforeStartingAProcess(t *testing.T) {
	root := t.TempDir()
	external := t.TempDir()
	stateDir := filepath.Join(root, ".mytube")
	if err := os.Symlink(external, stateDir); err != nil {
		t.Fatal(err)
	}
	options := testOptions(t)
	options.Paths = LibraryPaths{
		Root: root, StateDir: stateDir, IndexPath: filepath.Join(stateDir, "index.json"),
		UserStatePath: filepath.Join(stateDir, "user-state.json"), ThumbnailDir: filepath.Join(stateDir, "thumbnails"),
	}
	process := newFakeProcess()
	runtime := testRuntime(process)
	started := false
	runtime.Start = func(LaunchSpec) (Process, error) {
		started = true
		return process, nil
	}

	err := Run(context.Background(), options, runtime)

	if err == nil || !strings.Contains(err.Error(), "symlink") {
		t.Fatalf("Run() error = %v, want state symlink rejection", err)
	}
	if started {
		t.Fatal("Run() started Browser before state validation completed")
	}
	assertDirectoryEmpty(t, external)
}

func TestRunPollsUntilReadyPrintsAndOpensOnceThenWaitsForCleanExit(t *testing.T) {
	process := newFakeProcess()
	runtime := testRuntime(process)
	var healthURLs []string
	var launchNonce string
	runtime.Health = func(_ context.Context, url, nonce string) error {
		healthURLs = append(healthURLs, url)
		if launchNonce == "" {
			launchNonce = nonce
		} else if nonce != launchNonce {
			t.Fatalf("Health() nonce changed from %q to %q", launchNonce, nonce)
		}
		if len(healthURLs) < 3 {
			return errors.New("not ready")
		}
		return nil
	}
	var sleeps []time.Duration
	runtime.Sleep = func(_ context.Context, duration time.Duration) error {
		sleeps = append(sleeps, duration)
		return nil
	}
	var opened []string
	runtime.OpenURL = func(_ context.Context, url string) error {
		opened = append(opened, url)
		process.finish(nil)
		return nil
	}

	err := Run(context.Background(), testOptions(t), runtime)

	if err != nil {
		t.Fatalf("Run() error = %v", err)
	}
	if len(launchNonce) != 64 {
		t.Fatalf("Health() nonce length = %d, want 64 hex characters", len(launchNonce))
	}
	wantHealth := []string{
		"http://127.0.0.1:5174/api/health",
		"http://127.0.0.1:5174/api/health",
		"http://127.0.0.1:5174/api/health",
	}
	if !reflect.DeepEqual(healthURLs, wantHealth) {
		t.Fatalf("Health() URLs = %#v, want %#v", healthURLs, wantHealth)
	}
	if want := []time.Duration{50 * time.Millisecond, 50 * time.Millisecond}; !reflect.DeepEqual(sleeps, want) {
		t.Fatalf("Sleep() durations = %#v, want %#v", sleeps, want)
	}
	if want := []string{"http://127.0.0.1:5174"}; !reflect.DeepEqual(opened, want) {
		t.Fatalf("OpenURL() calls = %#v, want %#v", opened, want)
	}
	if got, want := runtime.Stdout.(*bytes.Buffer).String(), "MyTube Browser: http://127.0.0.1:5174\n"; got != want {
		t.Fatalf("stdout = %q, want %q", got, want)
	}
	if got := process.killCount(); got != 0 {
		t.Fatalf("Kill() calls = %d, want 0", got)
	}
	assertReaped(t, process)
}

func TestRunWarnsWhenOpenerFailsAndStillOwnsChildUntilExit(t *testing.T) {
	process := newFakeProcess()
	runtime := testRuntime(process)
	runtime.Health = func(context.Context, string, string) error { return nil }
	opened := make(chan struct{})
	runtime.OpenURL = func(context.Context, string) error {
		close(opened)
		return errors.New("Finder unavailable")
	}
	result := make(chan error, 1)
	go func() { result <- Run(context.Background(), testOptions(t), runtime) }()

	<-opened
	process.finish(nil)
	if err := <-result; err != nil {
		t.Fatalf("Run() error = %v, want nil after clean child exit", err)
	}
	if got := runtime.Stderr.(*bytes.Buffer).String(); !strings.Contains(got, "warning") || !strings.Contains(got, "Finder unavailable") {
		t.Fatalf("stderr = %q, want opener warning", got)
	}
	if got := process.killCount(); got != 0 {
		t.Fatalf("Kill() calls = %d, want 0", got)
	}
	assertReaped(t, process)
}

func TestRunPreservesChildExitCodeBeforeReadiness(t *testing.T) {
	process := newFakeProcess()
	process.finish(fakeExitError{code: 23})
	runtime := testRuntime(process)
	runtime.Health = func(context.Context, string, string) error { return errors.New("not ready") }
	runtime.Sleep = sleepUntilCanceled

	err := Run(context.Background(), testOptions(t), runtime)

	if got := ExitCode(err); got != 23 {
		t.Fatalf("ExitCode(Run()) = %d, want 23; error = %v", got, err)
	}
	if got := process.killCount(); got != 0 {
		t.Fatalf("Kill() calls = %d, want 0", got)
	}
	assertReaped(t, process)
}

func TestRunKillsAndReapsOwnedChildOnStartupTimeout(t *testing.T) {
	process := newFakeProcess()
	process.onKill = func() { process.finish(fakeExitError{code: 9}) }
	runtime := testRuntime(process)
	runtime.Health = func(context.Context, string, string) error { return errors.New("not ready") }
	runtime.Sleep = func(context.Context, time.Duration) error { return context.DeadlineExceeded }

	err := Run(context.Background(), testOptions(t), runtime)

	if err == nil || !strings.Contains(err.Error(), "http://127.0.0.1:5174/api/health") {
		t.Fatalf("Run() error = %v, want timeout error containing health URL", err)
	}
	if got := ExitCode(err); got != 1 {
		t.Fatalf("ExitCode(Run()) = %d, want 1", got)
	}
	if got := process.killCount(); got != 1 {
		t.Fatalf("Kill() calls = %d, want 1", got)
	}
	assertReaped(t, process)
}

func TestRunForwardsInterruptAndReturns130AfterReaping(t *testing.T) {
	process := newFakeProcess()
	process.onSignal = func(os.Signal) { process.finish(fakeExitError{code: 2}) }
	runtime := testRuntime(process)
	runtime.Health = func(context.Context, string, string) error { return errors.New("not ready") }
	runtime.Sleep = sleepUntilCanceled
	signals := make(chan os.Signal, 1)
	signals <- os.Interrupt
	runtime.Signals = signals

	err := Run(context.Background(), testOptions(t), runtime)

	if got := ExitCode(err); got != 130 {
		t.Fatalf("ExitCode(Run()) = %d, want 130; error = %v", got, err)
	}
	if got := process.signals(); !reflect.DeepEqual(got, []os.Signal{os.Interrupt}) {
		t.Fatalf("Signal() calls = %#v, want [%v]", got, os.Interrupt)
	}
	assertReaped(t, process)
}

func TestRunForwardsSIGTERMAndReturns143AfterReaping(t *testing.T) {
	process := newFakeProcess()
	process.onSignal = func(os.Signal) { process.finish(fakeExitError{code: 15}) }
	runtime := testRuntime(process)
	runtime.Health = func(context.Context, string, string) error { return errors.New("not ready") }
	runtime.Sleep = sleepUntilCanceled
	signals := make(chan os.Signal, 1)
	signals <- syscall.SIGTERM
	runtime.Signals = signals

	err := Run(context.Background(), testOptions(t), runtime)

	if got := ExitCode(err); got != 143 {
		t.Fatalf("ExitCode(Run()) = %d, want 143; error = %v", got, err)
	}
	if got := process.signals(); !reflect.DeepEqual(got, []os.Signal{syscall.SIGTERM}) {
		t.Fatalf("Signal() calls = %#v, want [%v]", got, syscall.SIGTERM)
	}
	assertReaped(t, process)
}

func TestRunNeverKillsAfterPortListenChildExit(t *testing.T) {
	process := newFakeProcess()
	process.finish(fakeExitError{code: 48, message: "listen tcp 127.0.0.1:5174: bind: address already in use"})
	runtime := testRuntime(process)
	runtime.Health = func(context.Context, string, string) error { return errors.New("not ready") }
	runtime.Sleep = sleepUntilCanceled

	err := Run(context.Background(), testOptions(t), runtime)

	if got := ExitCode(err); got != 48 {
		t.Fatalf("ExitCode(Run()) = %d, want 48; error = %v", got, err)
	}
	if got := process.killCount(); got != 0 {
		t.Fatalf("Kill() calls = %d, want 0", got)
	}
}

func TestRunCompletedChildWinsCompetingInterruptBeforeWaitPublication(t *testing.T) {
	process := newBoundaryFakeProcess()
	runtime := testRuntime(process)
	runtime.Health = func(context.Context, string, string) error { return nil }
	opened := make(chan struct{})
	runtime.OpenURL = func(context.Context, string) error {
		close(opened)
		return nil
	}
	signals := make(chan os.Signal)
	runtime.Signals = signals
	result := make(chan error, 1)
	go func() { result <- Run(context.Background(), testOptions(t), runtime) }()

	<-opened
	completionObserved, releaseCompletion := process.beginCompletion(fakeExitError{code: 47})
	<-completionObserved
	signalDelivered := make(chan struct{})
	go func() {
		signals <- os.Interrupt
		close(signalDelivered)
	}()
	<-signalDelivered
	<-process.controlAttempted
	close(releaseCompletion)
	err := <-result

	assertCompletedChildWon(t, process, err)
}

func TestRunCompletedChildWinsCompetingTimeoutBeforeWaitPublication(t *testing.T) {
	process := newBoundaryFakeProcess()
	runtime := testRuntime(process)
	healthEntered := make(chan struct{})
	runtime.Health = func(context.Context, string, string) error {
		close(healthEntered)
		return errors.New("not ready")
	}
	timeoutTriggered := make(chan struct{})
	runtime.Sleep = func(context.Context, time.Duration) error {
		<-timeoutTriggered
		return context.DeadlineExceeded
	}
	result := make(chan error, 1)
	go func() { result <- Run(context.Background(), testOptions(t), runtime) }()

	<-healthEntered
	completionObserved, releaseCompletion := process.beginCompletion(fakeExitError{code: 47})
	<-completionObserved
	close(timeoutTriggered)
	<-process.controlAttempted
	close(releaseCompletion)
	err := <-result

	assertCompletedChildWon(t, process, err)
}

func TestRunCompletedChildWinsCompetingCancellationBeforeWaitPublication(t *testing.T) {
	process := newBoundaryFakeProcess()
	runtime := testRuntime(process)
	runtime.Health = func(context.Context, string, string) error { return nil }
	opened := make(chan struct{})
	runtime.OpenURL = func(context.Context, string) error {
		close(opened)
		return nil
	}
	ctx, cancel := context.WithCancel(context.Background())
	result := make(chan error, 1)
	go func() { result <- Run(ctx, testOptions(t), runtime) }()

	<-opened
	completionObserved, releaseCompletion := process.beginCompletion(fakeExitError{code: 47})
	<-completionObserved
	cancel()
	<-process.controlAttempted
	close(releaseCompletion)
	err := <-result

	assertCompletedChildWon(t, process, err)
}

func TestRunJoinsCanceledReadinessPollerBeforeReturningAfterChildExit(t *testing.T) {
	process := newFakeProcess()
	runtime := testRuntime(process)
	runtime.Health = func(context.Context, string, string) error { return errors.New("not ready") }
	sleepEntered := make(chan struct{})
	cancelObserved := make(chan struct{})
	releaseSleep := make(chan struct{})
	events := make(chan string, 2)
	runtime.Sleep = func(ctx context.Context, _ time.Duration) error {
		close(sleepEntered)
		<-ctx.Done()
		close(cancelObserved)
		<-releaseSleep
		events <- "poller stopped"
		return ctx.Err()
	}
	result := make(chan error, 1)
	go func() {
		result <- Run(context.Background(), testOptions(t), runtime)
		events <- "run returned"
	}()

	<-sleepEntered
	process.finish(fakeExitError{code: 24})
	<-cancelObserved
	close(releaseSleep)
	if first := <-events; first != "poller stopped" {
		t.Fatalf("first completion event = %q, want readiness poller stopped", first)
	}
	err := <-result
	if got := ExitCode(err); got != 24 {
		t.Fatalf("ExitCode(Run()) = %d, want 24; error = %v", got, err)
	}
	if second := <-events; second != "run returned" {
		t.Fatalf("second completion event = %q, want Run returned", second)
	}
}

func TestProcessLifecycleTerminationReleasesControlLockBeforeWait(t *testing.T) {
	var underlyingSignalCalls int
	lifecycle := newProcessLifecycle(
		func(os.Signal) error {
			underlyingSignalCalls++
			return nil
		},
		func() error { return nil },
	)
	terminationEntered := make(chan struct{})
	waitEntered := make(chan struct{})
	releaseWait := make(chan struct{})
	terminationDone := make(chan struct{})
	go func() {
		lifecycle.terminateAndReap(
			func() error {
				close(terminationEntered)
				return nil
			},
			func() error {
				close(waitEntered)
				<-releaseWait
				return fakeExitError{code: 47}
			},
		)
		close(terminationDone)
	}()

	<-terminationEntered
	<-waitEntered
	controlResult := make(chan error, 1)
	go func() {
		_, completed, err := lifecycle.signal(os.Interrupt)
		if completed {
			controlResult <- errors.New("termination was published before Wait returned")
			return
		}
		controlResult <- err
	}()
	if err := <-controlResult; !errors.Is(err, os.ErrProcessDone) {
		t.Fatalf("Signal() error = %v, want os.ErrProcessDone while termination reaps", err)
	}
	if underlyingSignalCalls != 0 {
		t.Fatalf("underlying signal calls = %d, want 0 while termination reaps", underlyingSignalCalls)
	}
	close(releaseWait)
	<-terminationDone
	if got := ExitCode(childExit(lifecycle.wait())); got != 47 {
		t.Fatalf("published child exit code = %d, want 47", got)
	}
}

type boundaryFakeProcess struct {
	completionRequest  chan boundaryCompletion
	completionObserved chan struct{}
	controlAttempted   chan struct{}
	reaped             chan struct{}
	controlOnce        sync.Once
	reapOnce           sync.Once
	mu                 sync.Mutex
	completed          bool
	signalCalls        int
	killCalls          int
}

func newBoundaryFakeProcess() *boundaryFakeProcess {
	return &boundaryFakeProcess{
		completionRequest:  make(chan boundaryCompletion),
		completionObserved: make(chan struct{}),
		controlAttempted:   make(chan struct{}),
		reaped:             make(chan struct{}),
	}
}

func (process *boundaryFakeProcess) Wait() error {
	completion := <-process.completionRequest
	process.mu.Lock()
	process.completed = true
	process.mu.Unlock()
	close(process.completionObserved)
	<-completion.release
	process.reapOnce.Do(func() { close(process.reaped) })
	return completion.waitErr
}

func (process *boundaryFakeProcess) Signal(signal os.Signal) error {
	process.controlOnce.Do(func() { close(process.controlAttempted) })
	process.mu.Lock()
	defer process.mu.Unlock()
	completed := process.completed
	if completed {
		return os.ErrProcessDone
	}
	process.signalCalls++
	return nil
}

func (process *boundaryFakeProcess) Kill() error {
	process.controlOnce.Do(func() { close(process.controlAttempted) })
	process.mu.Lock()
	defer process.mu.Unlock()
	completed := process.completed
	if completed {
		return os.ErrProcessDone
	}
	process.killCalls++
	return nil
}

func (process *boundaryFakeProcess) beginCompletion(waitErr error) (<-chan struct{}, chan<- struct{}) {
	release := make(chan struct{})
	process.completionRequest <- boundaryCompletion{waitErr: waitErr, release: release}
	return process.completionObserved, release
}

func (process *boundaryFakeProcess) signalCount() int {
	process.mu.Lock()
	defer process.mu.Unlock()
	return process.signalCalls
}

func (process *boundaryFakeProcess) killCount() int {
	process.mu.Lock()
	defer process.mu.Unlock()
	return process.killCalls
}

func (process *boundaryFakeProcess) assertReaped(t *testing.T) {
	t.Helper()
	select {
	case <-process.reaped:
	default:
		t.Fatal("process was not reaped")
	}
}

func assertCompletedChildWon(t *testing.T, process *boundaryFakeProcess, err error) {
	t.Helper()
	if got := ExitCode(err); got != 47 {
		t.Fatalf("ExitCode(Run()) = %d, want completed child code 47; error = %v", got, err)
	}
	if got := process.signalCount(); got != 0 {
		t.Fatalf("underlying signal calls = %d, want 0 after child completed", got)
	}
	if got := process.killCount(); got != 0 {
		t.Fatalf("underlying kill calls = %d, want 0 after child completed", got)
	}
	process.assertReaped(t)
}

type boundaryCompletion struct {
	waitErr error
	release <-chan struct{}
}

type fakeExitError struct {
	code    int
	message string
}

func (err fakeExitError) Error() string {
	if err.message != "" {
		return err.message
	}
	return fmt.Sprintf("exit status %d", err.code)
}

func (err fakeExitError) ExitCode() int { return err.code }

type fakeProcess struct {
	life       *processLifecycle
	reaped     chan struct{}
	finishOnce sync.Once
	mu         sync.Mutex
	signalLog  []os.Signal
	kills      int
	onSignal   func(os.Signal)
	onKill     func()
}

func newFakeProcess() *fakeProcess {
	process := &fakeProcess{reaped: make(chan struct{})}
	process.life = newProcessLifecycle(process.recordSignal, process.recordKill)
	return process
}

func (process *fakeProcess) Wait() error {
	return process.life.wait()
}

func (process *fakeProcess) Signal(signal os.Signal) error {
	_, completed, err := process.life.signal(signal)
	if completed {
		return os.ErrProcessDone
	}
	return err
}

func (process *fakeProcess) Kill() error {
	_, completed, err := process.life.kill()
	if completed {
		return os.ErrProcessDone
	}
	return err
}

func (process *fakeProcess) processLifecycle() *processLifecycle {
	return process.life
}

func (process *fakeProcess) recordSignal(signal os.Signal) error {
	process.mu.Lock()
	process.signalLog = append(process.signalLog, signal)
	process.mu.Unlock()
	if process.onSignal != nil {
		process.onSignal(signal)
	}
	return nil
}

func (process *fakeProcess) recordKill() error {
	process.mu.Lock()
	process.kills++
	process.mu.Unlock()
	if process.onKill != nil {
		process.onKill()
	}
	return nil
}

func (process *fakeProcess) finish(err error) {
	process.finishOnce.Do(func() {
		go func() {
			close(process.reaped)
			process.life.publish(err)
		}()
	})
}

func (process *fakeProcess) signals() []os.Signal {
	process.mu.Lock()
	defer process.mu.Unlock()
	return append([]os.Signal(nil), process.signalLog...)
}

func (process *fakeProcess) killCount() int {
	process.mu.Lock()
	defer process.mu.Unlock()
	return process.kills
}

func testOptions(t *testing.T) Options {
	t.Helper()
	root := t.TempDir()
	state := filepath.Join(root, ".mytube")
	return Options{
		Layout: installlayout.Layout{
			SchemaVersion:     1,
			BrowserEntrypoint: "/prefix/libexec/mytube/browser/src/server/server.mjs",
			BrowserDist:       "/prefix/share/mytube/web",
			Player:            "/prefix/bin/pp",
		},
		Paths: LibraryPaths{
			Root:          root,
			StateDir:      state,
			IndexPath:     filepath.Join(state, "index.json"),
			UserStatePath: filepath.Join(state, "user-state.json"),
			ThumbnailDir:  filepath.Join(state, "thumbnails"),
		},
		Host:           "127.0.0.1",
		Port:           5174,
		StartupTimeout: 10 * time.Second,
	}
}

func testRuntime(process Process) Runtime {
	return Runtime{
		LookPath: func(string) (string, error) { return "/usr/local/bin/node", nil },
		Start: func(LaunchSpec) (Process, error) {
			return process, nil
		},
		ReserveListener: func(_ string, port int) (*listenerReservation, error) {
			file, err := os.Open(os.DevNull)
			if err != nil {
				return nil, err
			}
			return &listenerReservation{port: port, file: file}, nil
		},
		Health:  func(context.Context, string, string) error { return nil },
		Sleep:   func(context.Context, time.Duration) error { return nil },
		OpenURL: func(context.Context, string) error { return nil },
		Signals: make(chan os.Signal),
		Environ: []string{"PATH=/usr/local/bin:/usr/bin"},
		Stdout:  &bytes.Buffer{},
		Stderr:  &bytes.Buffer{},
	}
}

func sleepUntilCanceled(ctx context.Context, _ time.Duration) error {
	<-ctx.Done()
	return ctx.Err()
}

func assertReaped(t *testing.T, process *fakeProcess) {
	t.Helper()
	select {
	case <-process.reaped:
	default:
		t.Fatal("process was not reaped")
	}
}

func containsString(values []string, want string) bool {
	for _, value := range values {
		if value == want {
			return true
		}
	}
	return false
}

func assertFileClosed(t *testing.T, file *os.File) {
	t.Helper()
	if _, err := file.Stat(); !errors.Is(err, os.ErrClosed) {
		t.Fatalf("file.Stat() error = %v, want os.ErrClosed", err)
	}
}

type lockedBuffer struct {
	mu     sync.Mutex
	buffer bytes.Buffer
}

func (buffer *lockedBuffer) Write(value []byte) (int, error) {
	buffer.mu.Lock()
	defer buffer.mu.Unlock()
	return buffer.buffer.Write(value)
}

func (buffer *lockedBuffer) String() string {
	buffer.mu.Lock()
	defer buffer.mu.Unlock()
	return buffer.buffer.String()
}

package browse

import (
	"context"
	"crypto/rand"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net/http"
	"os"
	"os/exec"
	"path/filepath"
	"strconv"
	"strings"
	"sync"
	"syscall"
	"time"

	"mytube/internal/installlayout"
)

type Options struct {
	Layout         installlayout.Layout
	Paths          LibraryPaths
	Host           string
	Port           int
	StartupTimeout time.Duration
	launchNonce    string
	listenerFile   *os.File
}

type LaunchSpec struct {
	Program    string
	Args       []string
	Env        []string
	Dir        string
	Stdout     io.Writer
	Stderr     io.Writer
	ExtraFiles []*os.File
}

type Process interface {
	Wait() error
	Signal(os.Signal) error
	Kill() error
}

type Runtime struct {
	LookPath        func(string) (string, error)
	Start           func(LaunchSpec) (Process, error)
	ReserveListener func(string, int) (*listenerReservation, error)
	Health          func(context.Context, string, string) error
	Sleep           func(context.Context, time.Duration) error
	OpenURL         func(context.Context, string) error
	Signals         <-chan os.Signal
	Environ         []string
	Stdout          io.Writer
	Stderr          io.Writer
}

var browserEnvironmentKeys = map[string]struct{}{
	"VIDEO_BROWSER_ROOT":              {},
	"VIDEO_BROWSER_INDEX_PATH":        {},
	"VIDEO_BROWSER_USER_STATE_PATH":   {},
	"VIDEO_BROWSER_THUMBNAIL_DIR":     {},
	"VIDEO_BROWSER_DIST_DIR":          {},
	"VIDEO_BROWSER_PLAYER":            {},
	"VIDEO_BROWSER_TRANSLATOR":        {},
	"VIDEO_BROWSER_TRANSLATOR_RUNNER": {},
	"VIDEO_TRANSLATOR_BIN":            {},
	"VIDEO_BROWSER_HOST":              {},
	"VIDEO_BROWSER_PORT":              {},
	"VIDEO_BROWSER_LISTEN_FD":         {},
	"VIDEO_BROWSER_LAUNCH_NONCE":      {},
}

const (
	readinessPollInterval = 50 * time.Millisecond
	childListenerFD       = 3
)

func BuildLaunchSpec(options Options, nodePath string, inherited []string, stdout, stderr io.Writer) LaunchSpec {
	environment := make([]string, 0, len(inherited)+13)
	for _, value := range inherited {
		key, _, _ := strings.Cut(value, "=")
		if _, owned := browserEnvironmentKeys[key]; !owned {
			environment = append(environment, value)
		}
	}
	environment = append(environment,
		"VIDEO_BROWSER_ROOT="+options.Paths.Root,
		"VIDEO_BROWSER_INDEX_PATH="+options.Paths.IndexPath,
		"VIDEO_BROWSER_USER_STATE_PATH="+options.Paths.UserStatePath,
		"VIDEO_BROWSER_THUMBNAIL_DIR="+options.Paths.ThumbnailDir,
		"VIDEO_BROWSER_DIST_DIR="+options.Layout.BrowserDist,
		"VIDEO_BROWSER_PLAYER="+options.Layout.Player,
		"VIDEO_BROWSER_TRANSLATOR="+options.Layout.Translator,
		"VIDEO_BROWSER_TRANSLATOR_RUNNER="+options.Layout.TranslatorRunner,
		"VIDEO_TRANSLATOR_BIN="+options.Layout.Translator,
		"VIDEO_BROWSER_HOST="+options.Host,
		"VIDEO_BROWSER_PORT="+strconv.Itoa(options.Port),
	)
	var extraFiles []*os.File
	if options.listenerFile != nil {
		environment = append(environment, "VIDEO_BROWSER_LISTEN_FD="+strconv.Itoa(childListenerFD))
		extraFiles = []*os.File{options.listenerFile}
	}
	environment = append(environment, "VIDEO_BROWSER_LAUNCH_NONCE="+options.launchNonce)

	packageRoot := options.Layout.BrowserEntrypoint
	for range 3 {
		packageRoot = filepath.Dir(packageRoot)
	}
	return LaunchSpec{
		Program:    nodePath,
		Args:       []string{options.Layout.BrowserEntrypoint},
		Env:        environment,
		Dir:        filepath.Dir(packageRoot),
		Stdout:     stdout,
		Stderr:     stderr,
		ExtraFiles: extraFiles,
	}
}

func Run(ctx context.Context, options Options, runtime Runtime) error {
	applyDefaults(&options)
	if err := PrepareLibrary(options.Paths); err != nil {
		return err
	}
	nodePath, err := runtime.LookPath("node")
	if err != nil {
		return fmt.Errorf("find Node executable: %w", err)
	}
	options.launchNonce, err = newLaunchNonce()
	if err != nil {
		return fmt.Errorf("create Browser launch nonce: %w", err)
	}
	reservation, err := runtime.ReserveListener(options.Host, options.Port)
	if err != nil {
		return fmt.Errorf("reserve MyTube Browser listener: %w", err)
	}
	options.Port = reservation.port
	options.listenerFile = reservation.file
	process, startErr := runtime.Start(BuildLaunchSpec(options, nodePath, runtime.Environ, runtime.Stdout, runtime.Stderr))
	closeErr := reservation.Close()
	if startErr != nil {
		if closeErr != nil {
			return fmt.Errorf("start MyTube Browser: %w (close reserved listener: %v)", startErr, closeErr)
		}
		return fmt.Errorf("start MyTube Browser: %w", startErr)
	}

	lifecycle := newRunnerLifecycle(process)
	if closeErr != nil {
		return terminateForCancellation(lifecycle, fmt.Errorf("release reserved Browser listener: %w", closeErr))
	}

	baseURL := fmt.Sprintf("http://%s:%d", options.Host, options.Port)
	healthURL := baseURL + "/api/health"
	startupContext, cancelStartup := context.WithTimeout(ctx, options.StartupTimeout)
	probeResults := make(chan error, 1)
	probeDone := make(chan struct{})
	go func() {
		defer close(probeDone)
		pollHealth(startupContext, runtime, healthURL, options.launchNonce, probeResults)
	}()
	stopPolling := func() {
		cancelStartup()
		<-probeDone
	}

	signals := runtime.Signals
	for {
		if waitErr, exited := lifecycle.tryWait(); exited {
			stopPolling()
			return childExit(waitErr)
		}
		select {
		case <-lifecycle.done:
			stopPolling()
			return childExit(lifecycle.wait())
		case probeErr := <-probeResults:
			if probeErr == nil {
				stopPolling()
				fmt.Fprintf(runtime.Stdout, "MyTube Browser: %s\n", baseURL)
				if err := runtime.OpenURL(ctx, baseURL); err != nil {
					fmt.Fprintf(runtime.Stderr, "warning: could not open MyTube Browser: %v\n", err)
				}
				return waitAfterReadiness(ctx, lifecycle, signals)
			}
			stopPolling()
			if errors.Is(probeErr, context.DeadlineExceeded) {
				return terminateForTimeout(lifecycle, healthURL)
			}
			if ctx.Err() != nil {
				return terminateForCancellation(lifecycle, ctx.Err())
			}
			return terminateForCancellation(lifecycle, fmt.Errorf("poll Browser health: %w", probeErr))
		case <-startupContext.Done():
			stopPolling()
			if ctx.Err() != nil {
				return terminateForCancellation(lifecycle, ctx.Err())
			}
			return terminateForTimeout(lifecycle, healthURL)
		case signal, ok := <-signals:
			if !ok {
				signals = nil
				continue
			}
			stopPolling()
			return terminateForSignal(lifecycle, signal)
		}
	}
}

func ExitCode(err error) int {
	if err == nil {
		return 0
	}
	var child *childExitError
	if errors.As(err, &child) {
		return child.code
	}
	var interrupted *interruptError
	if errors.As(err, &interrupted) {
		return interrupted.code
	}
	return 1
}

func DefaultRuntime(stdout, stderr io.Writer, signals <-chan os.Signal) Runtime {
	return Runtime{
		LookPath:        exec.LookPath,
		Start:           startProcess,
		ReserveListener: reserveListener,
		Health:          health,
		Sleep:           sleep,
		OpenURL:         openURL,
		Signals:         signals,
		Environ:         os.Environ(),
		Stdout:          stdout,
		Stderr:          stderr,
	}
}

func applyDefaults(options *Options) {
	if options.Host == "" {
		options.Host = "127.0.0.1"
	}
	if options.Port == 0 {
		options.Port = 5174
	}
	if options.StartupTimeout == 0 {
		options.StartupTimeout = 10 * time.Second
	}
}

func pollHealth(ctx context.Context, runtime Runtime, healthURL, launchNonce string, result chan<- error) {
	for {
		if err := runtime.Health(ctx, healthURL, launchNonce); err == nil {
			result <- nil
			return
		}
		if err := runtime.Sleep(ctx, readinessPollInterval); err != nil {
			result <- err
			return
		}
	}
}

func newLaunchNonce() (string, error) {
	bytes := make([]byte, 32)
	if _, err := rand.Read(bytes); err != nil {
		return "", err
	}
	return hex.EncodeToString(bytes), nil
}

func health(ctx context.Context, url, launchNonce string) error {
	request, err := http.NewRequestWithContext(ctx, http.MethodGet, url, nil)
	if err != nil {
		return err
	}
	response, err := http.DefaultClient.Do(request)
	if err != nil {
		return err
	}
	defer response.Body.Close()
	if response.StatusCode != http.StatusOK {
		return fmt.Errorf("health endpoint returned %s", response.Status)
	}
	decoder := json.NewDecoder(io.LimitReader(response.Body, 1<<20))
	decoder.DisallowUnknownFields()
	var payload struct {
		OK          bool   `json:"ok"`
		LaunchNonce string `json:"launchNonce"`
	}
	if err := decoder.Decode(&payload); err != nil {
		return fmt.Errorf("decode health response: %w", err)
	}
	var extra any
	if err := decoder.Decode(&extra); err != io.EOF {
		if err == nil {
			return errors.New("health response contains multiple JSON values")
		}
		return fmt.Errorf("decode health response: %w", err)
	}
	if !payload.OK || payload.LaunchNonce != launchNonce {
		return errors.New("health response did not match this Browser launch")
	}
	return nil
}

func sleep(ctx context.Context, duration time.Duration) error {
	timer := time.NewTimer(duration)
	defer timer.Stop()
	select {
	case <-timer.C:
		return nil
	case <-ctx.Done():
		return ctx.Err()
	}
}

func waitAfterReadiness(ctx context.Context, lifecycle *runnerLifecycle, signals <-chan os.Signal) error {
	for {
		if waitErr, exited := lifecycle.tryWait(); exited {
			return childExit(waitErr)
		}
		select {
		case <-lifecycle.done:
			return childExit(lifecycle.wait())
		case signal, ok := <-signals:
			if !ok {
				signals = nil
				continue
			}
			return terminateForSignal(lifecycle, signal)
		case <-ctx.Done():
			return terminateForCancellation(lifecycle, ctx.Err())
		}
	}
}

func terminateForTimeout(lifecycle *runnerLifecycle, healthURL string) error {
	waitErr, completed, killErr := lifecycle.kill()
	if completed {
		return childExit(waitErr)
	}
	if errors.Is(killErr, os.ErrProcessDone) {
		return childExit(lifecycle.wait())
	}
	timeoutErr := fmt.Errorf("MyTube Browser did not become ready at %s before startup timeout", healthURL)
	if killErr != nil {
		timeoutErr = fmt.Errorf("%w (kill child: %v)", timeoutErr, killErr)
	}
	lifecycle.wait()
	return timeoutErr
}

func terminateForSignal(lifecycle *runnerLifecycle, signal os.Signal) error {
	waitErr, completed, signalErr := lifecycle.signal(signal)
	if completed {
		return childExit(waitErr)
	}
	if errors.Is(signalErr, os.ErrProcessDone) {
		return childExit(lifecycle.wait())
	}
	if signalErr != nil {
		waitErr, completed, killErr := lifecycle.kill()
		if completed {
			return childExit(waitErr)
		}
		if errors.Is(killErr, os.ErrProcessDone) {
			return childExit(lifecycle.wait())
		}
		lifecycle.wait()
		if killErr != nil {
			return fmt.Errorf("signal child with %v: %w (kill child: %v)", signal, signalErr, killErr)
		}
		return newInterruptError(signal)
	}
	lifecycle.wait()
	return newInterruptError(signal)
}

func terminateForCancellation(lifecycle *runnerLifecycle, cause error) error {
	waitErr, completed, killErr := lifecycle.kill()
	if completed {
		return childExit(waitErr)
	}
	if errors.Is(killErr, os.ErrProcessDone) {
		return childExit(lifecycle.wait())
	}
	if killErr != nil {
		cause = fmt.Errorf("%w (kill child: %v)", cause, killErr)
	}
	lifecycle.wait()
	return cause
}

type processLifecycle struct {
	done          chan struct{}
	mu            sync.Mutex
	completed     bool
	terminating   bool
	waitErr       error
	signalProcess func(os.Signal) error
	killProcess   func() error
}

type runnerLifecycle struct {
	process   Process
	done      chan struct{}
	mu        sync.Mutex
	completed bool
	waitErr   error
}

func newRunnerLifecycle(process Process) *runnerLifecycle {
	lifecycle := &runnerLifecycle{process: process, done: make(chan struct{})}
	go lifecycle.observeCompletion()
	return lifecycle
}

func (lifecycle *runnerLifecycle) observeCompletion() {
	waitErr := lifecycle.process.Wait()
	lifecycle.mu.Lock()
	lifecycle.waitErr = waitErr
	lifecycle.completed = true
	close(lifecycle.done)
	lifecycle.mu.Unlock()
}

func (lifecycle *runnerLifecycle) tryWait() (error, bool) {
	select {
	case <-lifecycle.done:
		return lifecycle.waitErr, true
	default:
		return nil, false
	}
}

func (lifecycle *runnerLifecycle) wait() error {
	<-lifecycle.done
	return lifecycle.waitErr
}

func (lifecycle *runnerLifecycle) signal(signal os.Signal) (waitErr error, completed bool, actionErr error) {
	return lifecycle.control(func() error { return lifecycle.process.Signal(signal) })
}

func (lifecycle *runnerLifecycle) kill() (waitErr error, completed bool, actionErr error) {
	return lifecycle.control(lifecycle.process.Kill)
}

func (lifecycle *runnerLifecycle) control(action func() error) (waitErr error, completed bool, actionErr error) {
	lifecycle.mu.Lock()
	defer lifecycle.mu.Unlock()
	if lifecycle.completed {
		return lifecycle.waitErr, true, nil
	}
	return nil, false, action()
}

func newProcessLifecycle(signalProcess func(os.Signal) error, killProcess func() error) *processLifecycle {
	return &processLifecycle{
		done:          make(chan struct{}),
		signalProcess: signalProcess,
		killProcess:   killProcess,
	}
}

func (lifecycle *processLifecycle) publish(waitErr error) {
	lifecycle.mu.Lock()
	defer lifecycle.mu.Unlock()
	lifecycle.publishLocked(waitErr)
}

func (lifecycle *processLifecycle) reap(wait func() error) {
	lifecycle.mu.Lock()
	defer lifecycle.mu.Unlock()
	lifecycle.publishLocked(wait())
}

func (lifecycle *processLifecycle) terminateAndReap(terminate func() error, wait func() error) {
	lifecycle.mu.Lock()
	if lifecycle.completed || lifecycle.terminating {
		lifecycle.mu.Unlock()
		return
	}
	lifecycle.terminating = true
	lifecycle.mu.Unlock()

	_ = terminate()
	lifecycle.publish(wait())
}

func (lifecycle *processLifecycle) publishLocked(waitErr error) {
	lifecycle.waitErr = waitErr
	lifecycle.completed = true
	close(lifecycle.done)
}

func (lifecycle *processLifecycle) tryWait() (error, bool) {
	select {
	case <-lifecycle.done:
		return lifecycle.waitErr, true
	default:
		return nil, false
	}
}

func (lifecycle *processLifecycle) wait() error {
	<-lifecycle.done
	return lifecycle.waitErr
}

func (lifecycle *processLifecycle) signal(signal os.Signal) (waitErr error, completed bool, actionErr error) {
	return lifecycle.control(func() error { return lifecycle.signalProcess(signal) })
}

func (lifecycle *processLifecycle) kill() (waitErr error, completed bool, actionErr error) {
	return lifecycle.control(lifecycle.killProcess)
}

func (lifecycle *processLifecycle) control(action func() error) (waitErr error, completed bool, actionErr error) {
	lifecycle.mu.Lock()
	defer lifecycle.mu.Unlock()
	if lifecycle.completed {
		return lifecycle.waitErr, true, nil
	}
	if lifecycle.terminating {
		return nil, false, os.ErrProcessDone
	}
	return nil, false, action()
}

type exitCoder interface {
	ExitCode() int
}

type childExitError struct {
	cause error
	code  int
}

func (err *childExitError) Error() string { return err.cause.Error() }
func (err *childExitError) Unwrap() error { return err.cause }

func childExit(err error) error {
	if err == nil {
		return nil
	}
	var coded exitCoder
	if errors.As(err, &coded) {
		code := coded.ExitCode()
		if code >= 0 {
			return &childExitError{cause: err, code: code}
		}
	}
	return fmt.Errorf("MyTube Browser process: %w", err)
}

type interruptError struct {
	signal os.Signal
	code   int
}

func (err *interruptError) Error() string { return fmt.Sprintf("interrupted by %v", err.signal) }

func newInterruptError(signal os.Signal) error {
	switch signal {
	case os.Interrupt, syscall.SIGINT:
		return &interruptError{signal: signal, code: 130}
	case syscall.SIGTERM:
		return &interruptError{signal: signal, code: 143}
	default:
		return fmt.Errorf("interrupted by %v", signal)
	}
}

//go:build darwin

package browse

import (
	"context"
	"fmt"
	"os"
	"os/exec"
	"syscall"
)

type commandProcess struct {
	cmd       *exec.Cmd
	lifecycle *processLifecycle
}

func startProcess(spec LaunchSpec) (Process, error) {
	kqueue, err := syscall.Kqueue()
	if err != nil {
		return nil, fmt.Errorf("create process exit monitor: %w", err)
	}
	cmd := exec.Command(spec.Program, spec.Args...)
	cmd.Env = spec.Env
	cmd.Dir = spec.Dir
	cmd.Stdout = spec.Stdout
	cmd.Stderr = spec.Stderr
	cmd.ExtraFiles = spec.ExtraFiles
	cmd.SysProcAttr = &syscall.SysProcAttr{Setpgid: true}
	if err := cmd.Start(); err != nil {
		syscall.Close(kqueue)
		return nil, err
	}
	process := &commandProcess{cmd: cmd}
	process.lifecycle = newProcessLifecycle(process.signalGroup, process.killGroup)
	change := syscall.Kevent_t{
		Ident:  uint64(cmd.Process.Pid),
		Filter: syscall.EVFILT_PROC,
		Flags:  syscall.EV_ADD | syscall.EV_ONESHOT,
		Fflags: syscall.NOTE_EXIT,
	}
	if _, err := syscall.Kevent(kqueue, []syscall.Kevent_t{change}, nil, nil); err != nil {
		syscall.Close(kqueue)
		_ = process.killGroup()
		_ = cmd.Wait()
		return nil, fmt.Errorf("monitor Browser process exit: %w", err)
	}
	go process.observeExit(kqueue)
	return process, nil
}

func (process *commandProcess) Wait() error {
	return process.lifecycle.wait()
}

func (process *commandProcess) Signal(signal os.Signal) error {
	_, completed, err := process.lifecycle.signal(signal)
	if completed {
		return os.ErrProcessDone
	}
	return err
}

func (process *commandProcess) Kill() error {
	_, completed, err := process.lifecycle.kill()
	if completed {
		return os.ErrProcessDone
	}
	return err
}

func (process *commandProcess) signalGroup(signal os.Signal) error {
	systemSignal, ok := signal.(syscall.Signal)
	if !ok {
		return fmt.Errorf("unsupported process signal %T", signal)
	}
	return syscall.Kill(-process.cmd.Process.Pid, systemSignal)
}

func (process *commandProcess) killGroup() error {
	return syscall.Kill(-process.cmd.Process.Pid, syscall.SIGKILL)
}

func (process *commandProcess) observeExit(kqueue int) {
	defer syscall.Close(kqueue)
	events := make([]syscall.Kevent_t, 1)
	for {
		n, err := syscall.Kevent(kqueue, nil, events, nil)
		if err == syscall.EINTR {
			continue
		}
		if err != nil || n == 0 {
			process.lifecycle.terminateAndReap(process.killGroup, process.cmd.Wait)
			return
		}
		process.lifecycle.reap(process.cmd.Wait)
		return
	}
}

func openURL(ctx context.Context, url string) error {
	return exec.CommandContext(ctx, "/usr/bin/open", url).Run()
}

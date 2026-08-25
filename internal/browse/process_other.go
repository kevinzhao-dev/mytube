//go:build !darwin

package browse

import (
	"context"
	"fmt"
	"os"
	"os/exec"
	"runtime"
)

type commandProcess struct {
	cmd *exec.Cmd
}

func startProcess(spec LaunchSpec) (Process, error) {
	cmd := exec.Command(spec.Program, spec.Args...)
	cmd.Env = spec.Env
	cmd.Dir = spec.Dir
	cmd.Stdout = spec.Stdout
	cmd.Stderr = spec.Stderr
	cmd.ExtraFiles = spec.ExtraFiles
	if err := cmd.Start(); err != nil {
		return nil, err
	}
	return &commandProcess{cmd: cmd}, nil
}

func (process *commandProcess) Wait() error {
	return process.cmd.Wait()
}

func (process *commandProcess) Signal(signal os.Signal) error {
	return process.cmd.Process.Signal(signal)
}

func (process *commandProcess) Kill() error {
	return process.cmd.Process.Kill()
}

func openURL(context.Context, string) error {
	return fmt.Errorf("automatic browser opening is unavailable on %s", runtime.GOOS)
}

package browse_test

import (
	"os"

	"mytube/internal/browse"
)

type externalProcess struct{}

func (*externalProcess) Wait() error            { return nil }
func (*externalProcess) Signal(os.Signal) error { return nil }
func (*externalProcess) Kill() error            { return nil }

var _ browse.Process = (*externalProcess)(nil)

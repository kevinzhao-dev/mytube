package main

import (
	"context"
	"errors"
	"flag"
	"fmt"
	"io"
	"os"
	"os/signal"
	"path/filepath"
	"syscall"

	"mytube/internal/browse"
	"mytube/internal/installlayout"
)

const topLevelHelp = `Usage: mytube <command> [options]

Commands:
  browse [path]  Open the MyTube Browser for a library
  help           Show this help

Use "mytube browse --help" for browse options.
`

const browseHelp = `Usage: mytube browse [path]

Open the MyTube Browser for a library.
If path is omitted, ~/Downloads is used.
`

type dependencies struct {
	Executable       func() (string, error)
	WorkingDirectory func() (string, error)
	HomeDirectory    func() (string, error)
	Browse           func(context.Context, installlayout.Layout, browse.LibraryPaths, io.Writer, io.Writer) error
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
	default:
		fmt.Fprintf(stderr, "mytube: unknown command %q\n", positional[0])
		return 2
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
		Browse: func(ctx context.Context, layout installlayout.Layout, paths browse.LibraryPaths, stdout, stderr io.Writer) error {
			signals := make(chan os.Signal, 1)
			signal.Notify(signals, os.Interrupt, syscall.SIGTERM)
			defer signal.Stop(signals)
			return browse.Run(ctx, browse.Options{Layout: layout, Paths: paths}, browse.DefaultRuntime(stdout, stderr, signals))
		},
	}
}

func main() {
	os.Exit(run(context.Background(), os.Args[1:], os.Stdout, os.Stderr, productionDependencies()))
}

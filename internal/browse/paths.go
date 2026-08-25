package browse

import (
	"fmt"
	"os"
	"path/filepath"
	"strings"
)

type LibraryPaths struct {
	Root          string
	StateDir      string
	IndexPath     string
	UserStatePath string
	ThumbnailDir  string
}

func ResolveLibrary(input, cwd, home string) (LibraryPaths, error) {
	if input == "" {
		input = "~/Downloads"
	}
	if input == "~" {
		input = home
	} else if strings.HasPrefix(input, "~/") {
		input = filepath.Join(home, input[2:])
	}
	if !filepath.IsAbs(input) {
		input = filepath.Join(cwd, input)
	}
	root := filepath.Clean(input)
	info, err := os.Stat(root)
	if err != nil {
		return LibraryPaths{}, fmt.Errorf("library path %q: %w", root, err)
	}
	if !info.IsDir() {
		return LibraryPaths{}, fmt.Errorf("library path %q is not a directory", root)
	}
	dir, err := os.Open(root)
	if err != nil {
		return LibraryPaths{}, fmt.Errorf("open library path %q: %w", root, err)
	}
	if err := dir.Close(); err != nil {
		return LibraryPaths{}, fmt.Errorf("close library path %q: %w", root, err)
	}
	return libraryPaths(root), nil
}

func PrepareLibrary(paths LibraryPaths) error {
	return prepareLibrary(paths, probeWritableDirectory)
}

func prepareLibrary(paths LibraryPaths, probe func(string) error) error {
	normalizedPaths := LibraryPaths{
		Root:          filepath.Clean(paths.Root),
		StateDir:      filepath.Clean(paths.StateDir),
		IndexPath:     filepath.Clean(paths.IndexPath),
		UserStatePath: filepath.Clean(paths.UserStatePath),
		ThumbnailDir:  filepath.Clean(paths.ThumbnailDir),
	}
	canonicalRoot, err := filepath.EvalSymlinks(normalizedPaths.Root)
	if err != nil {
		return fmt.Errorf("resolve library root %q for state directory %q: %w", paths.Root, paths.StateDir, err)
	}
	expected := libraryPaths(normalizedPaths.Root)
	if normalizedPaths != expected {
		return fmt.Errorf("state paths must remain within canonical library root %q; got state directory %q", canonicalRoot, paths.StateDir)
	}
	paths = normalizedPaths
	for _, path := range []string{paths.StateDir, paths.IndexPath, paths.UserStatePath, paths.ThumbnailDir} {
		if err := rejectExistingSymlink(path, paths.StateDir); err != nil {
			return err
		}
	}
	if err := os.MkdirAll(paths.ThumbnailDir, 0o755); err != nil {
		return fmt.Errorf("create writable state directory %q: %w", paths.StateDir, err)
	}
	for _, path := range []string{paths.StateDir, paths.ThumbnailDir} {
		if err := validateStateDirectory(canonicalRoot, paths.StateDir, path); err != nil {
			return err
		}
		if err := probe(path); err != nil {
			return fmt.Errorf("state directory %q is not writable at %q: %w", paths.StateDir, path, err)
		}
	}
	return nil
}

func libraryPaths(root string) LibraryPaths {
	stateDir := filepath.Join(root, ".mytube")
	return LibraryPaths{
		Root:          root,
		StateDir:      stateDir,
		IndexPath:     filepath.Join(stateDir, "index.json"),
		UserStatePath: filepath.Join(stateDir, "user-state.json"),
		ThumbnailDir:  filepath.Join(stateDir, "thumbnails"),
	}
}

func rejectExistingSymlink(path, stateDir string) error {
	info, err := os.Lstat(path)
	if os.IsNotExist(err) {
		return nil
	}
	if err != nil {
		return fmt.Errorf("inspect state path %q for state directory %q: %w", path, stateDir, err)
	}
	if info.Mode()&os.ModeSymlink != 0 {
		return fmt.Errorf("state path %q for state directory %q must not be a symlink", path, stateDir)
	}
	return nil
}

func validateStateDirectory(root, stateDir, path string) error {
	info, err := os.Lstat(path)
	if err != nil {
		return fmt.Errorf("inspect state directory path %q for %q: %w", path, stateDir, err)
	}
	if info.Mode()&os.ModeSymlink != 0 {
		return fmt.Errorf("state directory path %q for %q must not be a symlink", path, stateDir)
	}
	if !info.IsDir() {
		return fmt.Errorf("state directory path %q for %q must be a directory", path, stateDir)
	}
	canonicalPath, err := filepath.EvalSymlinks(path)
	if err != nil {
		return fmt.Errorf("resolve state directory path %q for %q: %w", path, stateDir, err)
	}
	relative, err := filepath.Rel(root, canonicalPath)
	if err != nil || relative == ".." || strings.HasPrefix(relative, ".."+string(filepath.Separator)) {
		return fmt.Errorf("state directory path %q escapes canonical library root %q", path, root)
	}
	return nil
}

func probeWritableDirectory(path string) error {
	file, err := os.CreateTemp(path, ".mytube-write-probe-")
	if err != nil {
		return fmt.Errorf("create temporary file: %w", err)
	}
	probePath := file.Name()
	closeErr := file.Close()
	removeErr := os.Remove(probePath)
	if closeErr != nil {
		if removeErr != nil {
			return fmt.Errorf("close temporary file: %w (remove %q: %v)", closeErr, probePath, removeErr)
		}
		return fmt.Errorf("close temporary file: %w", closeErr)
	}
	if removeErr != nil {
		return fmt.Errorf("remove temporary file %q: %w", probePath, removeErr)
	}
	return nil
}

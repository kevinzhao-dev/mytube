package browse

import (
	"errors"
	"os"
	"path/filepath"
	"strings"
	"testing"
)

func TestResolveLibraryDefaultsToDownloads(t *testing.T) {
	home := t.TempDir()
	library := filepath.Join(home, "Downloads")
	if err := os.Mkdir(library, 0o755); err != nil {
		t.Fatal(err)
	}
	got, err := ResolveLibrary("", "/unused", home)
	if err != nil {
		t.Fatal(err)
	}
	assertPaths(t, got, library)
}

func TestResolveLibraryExpandsTilde(t *testing.T) {
	home := t.TempDir()
	library := filepath.Join(home, "Videos")
	if err := os.Mkdir(library, 0o755); err != nil {
		t.Fatal(err)
	}
	got, err := ResolveLibrary("~/Videos", "/unused", home)
	if err != nil {
		t.Fatal(err)
	}
	assertPaths(t, got, library)
}

func TestResolveLibraryExpandsStandaloneTildeToHome(t *testing.T) {
	home := t.TempDir()
	got, err := ResolveLibrary("~", "/unused", home)
	if err != nil {
		t.Fatal(err)
	}
	assertPaths(t, got, filepath.Clean(home))
}

func TestResolveLibraryMakesRelativePathAbsolute(t *testing.T) {
	cwd := t.TempDir()
	library := filepath.Join(cwd, "media")
	if err := os.Mkdir(library, 0o755); err != nil {
		t.Fatal(err)
	}
	got, err := ResolveLibrary("media", cwd, "/unused")
	if err != nil {
		t.Fatal(err)
	}
	assertPaths(t, got, library)
}

func TestResolveLibraryRejectsMissingPath(t *testing.T) {
	_, err := ResolveLibrary("/does/not/exist", "/unused", "/unused")
	if err == nil {
		t.Fatal("ResolveLibrary() succeeded for missing path")
	}
}

func TestResolveLibraryRejectsRegularFile(t *testing.T) {
	file := filepath.Join(t.TempDir(), "library")
	if err := os.WriteFile(file, nil, 0o644); err != nil {
		t.Fatal(err)
	}
	_, err := ResolveLibrary(file, "/unused", "/unused")
	if err == nil {
		t.Fatal("ResolveLibrary() succeeded for regular file")
	}
}

func TestPrepareLibraryCreatesOnlyMyTubeState(t *testing.T) {
	library := t.TempDir()
	paths := LibraryPaths{Root: library, StateDir: filepath.Join(library, ".mytube"), IndexPath: filepath.Join(library, ".mytube", "index.json"), UserStatePath: filepath.Join(library, ".mytube", "user-state.json"), ThumbnailDir: filepath.Join(library, ".mytube", "thumbnails")}
	if err := PrepareLibrary(paths); err != nil {
		t.Fatal(err)
	}
	for _, path := range []string{paths.StateDir, paths.ThumbnailDir} {
		if info, err := os.Stat(path); err != nil || !info.IsDir() {
			t.Fatalf("%q is not a directory: %v", path, err)
		} else if info.Mode().Perm()&0o200 == 0 {
			t.Fatalf("%q is not user writable: mode %o", path, info.Mode().Perm())
		}
	}
	for _, path := range []string{paths.IndexPath, paths.UserStatePath} {
		if _, err := os.Stat(path); !os.IsNotExist(err) {
			t.Fatalf("%q exists or could not be checked: %v", path, err)
		}
	}
	stateEntries, err := os.ReadDir(paths.StateDir)
	if err != nil {
		t.Fatal(err)
	}
	if len(stateEntries) != 1 || stateEntries[0].Name() != "thumbnails" {
		t.Fatalf("state directory entries = %#v, want only thumbnails", stateEntries)
	}
	thumbnailEntries, err := os.ReadDir(paths.ThumbnailDir)
	if err != nil {
		t.Fatal(err)
	}
	if len(thumbnailEntries) != 0 {
		t.Fatalf("thumbnail directory retained write probes: %#v", thumbnailEntries)
	}
}

func TestPrepareLibraryRejectsNonWritableState(t *testing.T) {
	library := t.TempDir()
	stateDir := filepath.Join(library, ".mytube")
	thumbnailDir := filepath.Join(stateDir, "thumbnails")
	if err := os.MkdirAll(thumbnailDir, 0o755); err != nil {
		t.Fatal(err)
	}
	if err := os.Chmod(stateDir, 0o555); err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { os.Chmod(stateDir, 0o755) })
	paths := LibraryPaths{Root: library, StateDir: stateDir, ThumbnailDir: thumbnailDir}
	err := PrepareLibrary(paths)
	if err == nil || !strings.Contains(err.Error(), stateDir) {
		t.Fatalf("PrepareLibrary() error = %v, want state directory %q", err, stateDir)
	}
}

func TestPrepareLibraryRequiresDirectoryTraversalAccess(t *testing.T) {
	library := t.TempDir()
	stateDir := filepath.Join(library, ".mytube")
	thumbnailDir := filepath.Join(stateDir, "thumbnails")
	if err := os.MkdirAll(thumbnailDir, 0o755); err != nil {
		t.Fatal(err)
	}
	if err := os.Chmod(stateDir, 0o644); err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { _ = os.Chmod(stateDir, 0o755) })
	paths := LibraryPaths{Root: library, StateDir: stateDir, IndexPath: filepath.Join(stateDir, "index.json"), UserStatePath: filepath.Join(stateDir, "user-state.json"), ThumbnailDir: thumbnailDir}
	err := PrepareLibrary(paths)
	if err == nil {
		if os.Geteuid() == 0 {
			t.Skip("elevated user bypassed directory access restrictions; deterministic probe coverage runs separately")
		}
		t.Fatal("PrepareLibrary() succeeded without directory traversal access")
	}
	if !strings.Contains(err.Error(), stateDir) {
		t.Fatalf("PrepareLibrary() error = %v, want state path %q", err, stateDir)
	}
}

func TestPrepareLibrarySurfacesDeterministicProbeFailure(t *testing.T) {
	library := t.TempDir()
	stateDir := filepath.Join(library, ".mytube")
	thumbnailDir := filepath.Join(stateDir, "thumbnails")
	paths := LibraryPaths{Root: library, StateDir: stateDir, IndexPath: filepath.Join(stateDir, "index.json"), UserStatePath: filepath.Join(stateDir, "user-state.json"), ThumbnailDir: thumbnailDir}
	probeErr := errors.New("access denied by fixture")
	err := prepareLibrary(paths, func(path string) error {
		if path == thumbnailDir {
			return probeErr
		}
		return nil
	})
	if !errors.Is(err, probeErr) || !strings.Contains(err.Error(), stateDir) || !strings.Contains(err.Error(), thumbnailDir) {
		t.Fatalf("prepareLibrary() error = %v, want wrapped access error naming state and thumbnail paths", err)
	}
}

func TestPrepareLibraryRejectsEscapingDerivedStatePaths(t *testing.T) {
	library := t.TempDir()
	external := t.TempDir()
	paths := LibraryPaths{
		Root: library, StateDir: external, IndexPath: filepath.Join(external, "index.json"),
		UserStatePath: filepath.Join(external, "user-state.json"), ThumbnailDir: filepath.Join(external, "thumbnails"),
	}
	err := PrepareLibrary(paths)
	if err == nil || !strings.Contains(err.Error(), filepath.Clean(library)) {
		t.Fatalf("PrepareLibrary() error = %v, want rejection naming canonical library %q", err, filepath.Clean(library))
	}
	if _, statErr := os.Lstat(paths.ThumbnailDir); !os.IsNotExist(statErr) {
		t.Fatalf("external thumbnail path was modified: %v", statErr)
	}
}

func TestPrepareLibraryAcceptsLexicallyEquivalentDerivedStatePaths(t *testing.T) {
	library := t.TempDir()
	root := library + string(filepath.Separator) + string(filepath.Separator) + "."
	stateDir := root + string(filepath.Separator) + ".mytube"
	paths := LibraryPaths{
		Root: root, StateDir: stateDir, IndexPath: stateDir + string(filepath.Separator) + "index.json",
		UserStatePath: stateDir + string(filepath.Separator) + "user-state.json", ThumbnailDir: stateDir + string(filepath.Separator) + "thumbnails",
	}

	if err := PrepareLibrary(paths); err != nil {
		t.Fatalf("PrepareLibrary() error = %v, want lexically equivalent paths accepted", err)
	}
	if info, err := os.Stat(filepath.Join(library, ".mytube", "thumbnails")); err != nil || !info.IsDir() {
		t.Fatalf("thumbnail directory was not created: info=%v err=%v", info, err)
	}
}

func TestPrepareLibraryRejectsMyTubeSymlinkEscapeWithoutModifyingTarget(t *testing.T) {
	library := t.TempDir()
	external := t.TempDir()
	stateDir := filepath.Join(library, ".mytube")
	if err := os.Symlink(external, stateDir); err != nil {
		t.Fatal(err)
	}
	paths := LibraryPaths{Root: library, StateDir: stateDir, IndexPath: filepath.Join(stateDir, "index.json"), UserStatePath: filepath.Join(stateDir, "user-state.json"), ThumbnailDir: filepath.Join(stateDir, "thumbnails")}
	err := PrepareLibrary(paths)
	if err == nil || !strings.Contains(err.Error(), stateDir) || !strings.Contains(err.Error(), "symlink") {
		t.Fatalf("PrepareLibrary() error = %v, want .mytube symlink rejection", err)
	}
	assertDirectoryEmpty(t, external)
}

func TestPrepareLibraryRejectsThumbnailSymlinkEscapeWithoutModifyingTarget(t *testing.T) {
	library := t.TempDir()
	external := t.TempDir()
	stateDir := filepath.Join(library, ".mytube")
	if err := os.Mkdir(stateDir, 0o755); err != nil {
		t.Fatal(err)
	}
	thumbnailDir := filepath.Join(stateDir, "thumbnails")
	if err := os.Symlink(external, thumbnailDir); err != nil {
		t.Fatal(err)
	}
	paths := LibraryPaths{Root: library, StateDir: stateDir, IndexPath: filepath.Join(stateDir, "index.json"), UserStatePath: filepath.Join(stateDir, "user-state.json"), ThumbnailDir: thumbnailDir}
	err := PrepareLibrary(paths)
	if err == nil || !strings.Contains(err.Error(), thumbnailDir) || !strings.Contains(err.Error(), "symlink") {
		t.Fatalf("PrepareLibrary() error = %v, want thumbnails symlink rejection", err)
	}
	assertDirectoryEmpty(t, external)
}

func assertDirectoryEmpty(t *testing.T, directory string) {
	t.Helper()
	entries, err := os.ReadDir(directory)
	if err != nil {
		t.Fatal(err)
	}
	if len(entries) != 0 {
		t.Fatalf("external target %q was modified: %#v", directory, entries)
	}
}

func assertPaths(t *testing.T, got LibraryPaths, library string) {
	t.Helper()
	want := LibraryPaths{Root: library, StateDir: filepath.Join(library, ".mytube"), IndexPath: filepath.Join(library, ".mytube", "index.json"), UserStatePath: filepath.Join(library, ".mytube", "user-state.json"), ThumbnailDir: filepath.Join(library, ".mytube", "thumbnails")}
	if got != want {
		t.Fatalf("ResolveLibrary() = %#v, want %#v", got, want)
	}
}

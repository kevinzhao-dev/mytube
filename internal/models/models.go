package models

import (
	"context"
	"crypto/sha256"
	"encoding/hex"
	"errors"
	"fmt"
	"hash"
	"io"
	"net/http"
	"os"
	"path/filepath"
	"strings"
	"syscall"
)

const DefaultModelID = "qwen3.8-27b-q5"

type Spec struct {
	ID              string
	Filename        string
	URL             string
	SHA256          string
	Size            int64
	TranslatorModel string
}

var qwen38Q5 = Spec{
	ID:       DefaultModelID,
	Filename: "Qwen3.8-27B-UD-Q5_K_M.gguf",
	URL: "https://huggingface.co/unsloth/Qwen3.8-27B-GGUF/resolve/" +
		"313447f257f7ebde0b968e4778feef774546ed81/Qwen3.8-27B-UD-Q5_K_M.gguf?download=true",
	SHA256:          "2de73110cb254cbf09b54b717578dadff12ef1194e7271527e68202f39ba4bfd",
	Size:            19_771_509_664,
	TranslatorModel: "qwen3.8-27b-local",
}

func Lookup(id string) (Spec, bool) {
	if id == DefaultModelID {
		return qwen38Q5, true
	}
	return Spec{}, false
}

type Installer struct {
	Client         *http.Client
	AvailableSpace func(string) (uint64, error)
}

func DefaultInstaller() Installer {
	return Installer{
		Client:         http.DefaultClient,
		AvailableSpace: availableSpace,
	}
}

func (installer Installer) Install(ctx context.Context, spec Spec, modelsDir string, output io.Writer) (string, error) {
	if err := validateSpec(spec); err != nil {
		return "", err
	}
	if !filepath.IsAbs(modelsDir) {
		return "", fmt.Errorf("models directory must be absolute: %q", modelsDir)
	}
	if installer.Client == nil {
		return "", errors.New("model installer HTTP client is nil")
	}
	if installer.AvailableSpace == nil {
		return "", errors.New("model installer disk-space checker is nil")
	}
	if output == nil {
		output = io.Discard
	}
	if err := os.MkdirAll(modelsDir, 0o755); err != nil {
		return "", fmt.Errorf("create models directory %q: %w", modelsDir, err)
	}
	destination := filepath.Join(modelsDir, spec.Filename)
	if info, err := os.Stat(destination); err == nil {
		if !info.Mode().IsRegular() {
			return "", fmt.Errorf("model destination is not a regular file: %q", destination)
		}
		if err := verifyFile(destination, spec); err != nil {
			return "", fmt.Errorf("existing model is invalid: %w", err)
		}
		fmt.Fprintf(output, "Model already installed and verified: %s\n", destination)
		return destination, nil
	} else if !errors.Is(err, os.ErrNotExist) {
		return "", fmt.Errorf("inspect model destination %q: %w", destination, err)
	}

	partial := destination + ".partial"
	if partialInfo, err := os.Lstat(partial); err == nil {
		if partialInfo.Mode()&os.ModeSymlink != 0 || !partialInfo.Mode().IsRegular() {
			return "", fmt.Errorf("partial model is not a regular file: %q", partial)
		}
	} else if !errors.Is(err, os.ErrNotExist) {
		return "", fmt.Errorf("inspect partial model %q: %w", partial, err)
	}
	file, err := os.OpenFile(partial, os.O_CREATE|os.O_RDWR, 0o644)
	if err != nil {
		return "", fmt.Errorf("open partial model %q: %w", partial, err)
	}
	closed := false
	defer func() {
		if !closed {
			_ = file.Close()
		}
	}()
	info, err := file.Stat()
	if err != nil {
		return "", fmt.Errorf("inspect partial model: %w", err)
	}
	current := info.Size()
	if current < 0 || current > spec.Size {
		if err := file.Truncate(0); err != nil {
			return "", fmt.Errorf("reset oversized partial model: %w", err)
		}
		current = 0
	}
	free, err := installer.AvailableSpace(modelsDir)
	if err != nil {
		return "", fmt.Errorf("check free space for %q: %w", modelsDir, err)
	}
	remaining := uint64(spec.Size - current)
	if free < remaining {
		return "", fmt.Errorf("not enough free space in %q: need %s, have %s", modelsDir, formatBytes(remaining), formatBytes(free))
	}

	hasher := sha256.New()
	if current > 0 {
		if _, err := file.Seek(0, io.SeekStart); err != nil {
			return "", fmt.Errorf("seek partial model: %w", err)
		}
		if _, err := io.CopyN(hasher, file, current); err != nil {
			return "", fmt.Errorf("hash partial model: %w", err)
		}
	}
	if current == spec.Size {
		return finishInstall(file, &closed, partial, destination, spec, hasher, output)
	}

	request, err := http.NewRequestWithContext(ctx, http.MethodGet, spec.URL, nil)
	if err != nil {
		return "", fmt.Errorf("create model download request: %w", err)
	}
	if current > 0 {
		request.Header.Set("Range", fmt.Sprintf("bytes=%d-", current))
		fmt.Fprintf(output, "Resuming %s at %s of %s\n", spec.ID, formatBytes(uint64(current)), formatBytes(uint64(spec.Size)))
	} else {
		fmt.Fprintf(output, "Downloading %s (%s) to %s\n", spec.ID, formatBytes(uint64(spec.Size)), destination)
	}
	response, err := installer.Client.Do(request)
	if err != nil {
		return "", fmt.Errorf("download model: %w", err)
	}
	defer response.Body.Close()

	switch {
	case current > 0 && response.StatusCode == http.StatusPartialContent:
		wantPrefix := fmt.Sprintf("bytes %d-", current)
		if !strings.HasPrefix(response.Header.Get("Content-Range"), wantPrefix) {
			return "", fmt.Errorf("download server returned invalid Content-Range %q, want prefix %q", response.Header.Get("Content-Range"), wantPrefix)
		}
	case response.StatusCode == http.StatusOK:
		if err := file.Truncate(0); err != nil {
			return "", fmt.Errorf("restart partial model: %w", err)
		}
		current = 0
		hasher.Reset()
	case response.StatusCode < 200 || response.StatusCode >= 300:
		return "", fmt.Errorf("download model: server returned %s", response.Status)
	default:
		return "", fmt.Errorf("download model: unexpected server response %s", response.Status)
	}
	if _, err := file.Seek(current, io.SeekStart); err != nil {
		return "", fmt.Errorf("seek partial model for append: %w", err)
	}
	progress := newProgressWriter(io.MultiWriter(file, hasher), output, current, spec.Size)
	if _, err := io.Copy(progress, response.Body); err != nil {
		return "", fmt.Errorf("write partial model: %w", err)
	}
	return finishInstall(file, &closed, partial, destination, spec, hasher, output)
}

func finishInstall(file *os.File, closed *bool, partial, destination string, spec Spec, hasher hash.Hash, output io.Writer) (string, error) {
	info, err := file.Stat()
	if err != nil {
		return "", fmt.Errorf("inspect downloaded model: %w", err)
	}
	if info.Size() != spec.Size {
		return "", fmt.Errorf("downloaded model size is %d bytes, want %d; partial download kept at %s", info.Size(), spec.Size, partial)
	}
	gotHash := hex.EncodeToString(hasher.Sum(nil))
	if gotHash != spec.SHA256 {
		closeErr := file.Close()
		*closed = true
		removeErr := os.Remove(partial)
		if closeErr != nil || removeErr != nil {
			return "", fmt.Errorf("downloaded model SHA-256 is %s, want %s; remove invalid partial: close=%v remove=%v", gotHash, spec.SHA256, closeErr, removeErr)
		}
		return "", fmt.Errorf("downloaded model SHA-256 is %s, want %s; invalid partial download removed", gotHash, spec.SHA256)
	}
	if err := file.Sync(); err != nil {
		return "", fmt.Errorf("sync downloaded model: %w", err)
	}
	if err := file.Close(); err != nil {
		return "", fmt.Errorf("close downloaded model: %w", err)
	}
	*closed = true
	if err := os.Rename(partial, destination); err != nil {
		return "", fmt.Errorf("install verified model: %w", err)
	}
	fmt.Fprintf(output, "Verified SHA-256 and installed model: %s\n", destination)
	return destination, nil
}

type progressWriter struct {
	destination io.Writer
	output      io.Writer
	written     int64
	total       int64
	nextReport  int64
}

func newProgressWriter(destination, output io.Writer, current, total int64) *progressWriter {
	const step = int64(1024 * 1024 * 1024)
	return &progressWriter{
		destination: destination,
		output:      output,
		written:     current,
		total:       total,
		nextReport:  (current/step + 1) * step,
	}
}

func (writer *progressWriter) Write(content []byte) (int, error) {
	written, err := writer.destination.Write(content)
	writer.written += int64(written)
	if writer.written >= writer.nextReport {
		fmt.Fprintf(writer.output, "Downloaded %s of %s\n", formatBytes(uint64(writer.written)), formatBytes(uint64(writer.total)))
		const step = int64(1024 * 1024 * 1024)
		writer.nextReport = (writer.written/step + 1) * step
	}
	return written, err
}

func validateSpec(spec Spec) error {
	if spec.ID == "" || spec.Filename == "" || spec.URL == "" || spec.TranslatorModel == "" {
		return errors.New("model specification is incomplete")
	}
	if filepath.Base(spec.Filename) != spec.Filename {
		return fmt.Errorf("model filename must not contain a directory: %q", spec.Filename)
	}
	if spec.Size <= 0 {
		return errors.New("model size must be positive")
	}
	if len(spec.SHA256) != sha256.Size*2 {
		return errors.New("model SHA-256 must contain 64 hexadecimal characters")
	}
	if _, err := hex.DecodeString(spec.SHA256); err != nil {
		return fmt.Errorf("model SHA-256 is invalid: %w", err)
	}
	return nil
}

func verifyFile(path string, spec Spec) error {
	file, err := os.Open(path)
	if err != nil {
		return err
	}
	defer file.Close()
	info, err := file.Stat()
	if err != nil {
		return err
	}
	if info.Size() != spec.Size {
		return fmt.Errorf("%q is %d bytes, want %d", path, info.Size(), spec.Size)
	}
	hasher := sha256.New()
	if _, err := io.Copy(hasher, file); err != nil {
		return err
	}
	if got := hex.EncodeToString(hasher.Sum(nil)); got != spec.SHA256 {
		return fmt.Errorf("%q SHA-256 is %s, want %s", path, got, spec.SHA256)
	}
	return nil
}

func availableSpace(path string) (uint64, error) {
	var stats syscall.Statfs_t
	if err := syscall.Statfs(path, &stats); err != nil {
		return 0, err
	}
	return uint64(stats.Bavail) * uint64(stats.Bsize), nil
}

func formatBytes(value uint64) string {
	const gib = uint64(1024 * 1024 * 1024)
	const mib = uint64(1024 * 1024)
	if value >= gib {
		return fmt.Sprintf("%.1f GiB", float64(value)/float64(gib))
	}
	return fmt.Sprintf("%.1f MiB", float64(value)/float64(mib))
}

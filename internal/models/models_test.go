package models

import (
	"bytes"
	"context"
	"crypto/sha256"
	"encoding/hex"
	"io"
	"net/http"
	"os"
	"path/filepath"
	"strings"
	"testing"
)

type roundTripFunc func(*http.Request) (*http.Response, error)

func (function roundTripFunc) RoundTrip(request *http.Request) (*http.Response, error) {
	return function(request)
}

func response(status int, headers http.Header, content []byte) *http.Response {
	return &http.Response{
		StatusCode: status,
		Status:     http.StatusText(status),
		Header:     headers,
		Body:       io.NopCloser(bytes.NewReader(content)),
	}
}

func testSpec(url string, content []byte) Spec {
	hash := sha256.Sum256(content)
	return Spec{
		ID:              "fixture",
		Filename:        "fixture.gguf",
		URL:             url,
		SHA256:          hex.EncodeToString(hash[:]),
		Size:            int64(len(content)),
		TranslatorModel: "fixture-local",
	}
}

func testInstaller(client *http.Client) Installer {
	return Installer{
		Client:         client,
		AvailableSpace: func(string) (uint64, error) { return 1 << 40, nil },
	}
}

func TestInstallDownloadsVerifiesAndReusesModel(t *testing.T) {
	content := []byte("GGUF fixture content")
	requests := 0
	client := &http.Client{Transport: roundTripFunc(func(_ *http.Request) (*http.Response, error) {
		requests++
		return response(http.StatusOK, make(http.Header), content), nil
	})}
	dir := t.TempDir()
	output := &bytes.Buffer{}
	installer := testInstaller(client)

	path, err := installer.Install(context.Background(), testSpec("https://example.test/model", content), dir, output)
	if err != nil {
		t.Fatal(err)
	}
	got, err := os.ReadFile(path)
	if err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(got, content) {
		t.Fatalf("installed content = %q", got)
	}
	if requests != 1 {
		t.Fatalf("requests = %d, want 1", requests)
	}
	if _, err := installer.Install(context.Background(), testSpec("https://example.test/model", content), dir, io.Discard); err != nil {
		t.Fatal(err)
	}
	if requests != 1 {
		t.Fatalf("verified existing model made another request; requests = %d", requests)
	}
}

func TestInstallResumesPartialDownload(t *testing.T) {
	content := []byte("GGUF resumable fixture")
	client := &http.Client{Transport: roundTripFunc(func(request *http.Request) (*http.Response, error) {
		if got := request.Header.Get("Range"); got != "bytes=5-" {
			t.Errorf("Range = %q, want bytes=5-", got)
		}
		headers := make(http.Header)
		headers.Set("Content-Range", "bytes 5-21/22")
		return response(http.StatusPartialContent, headers, content[5:]), nil
	})}
	dir := t.TempDir()
	spec := testSpec("https://example.test/model", content)
	partial := filepath.Join(dir, spec.Filename+".partial")
	if err := os.WriteFile(partial, content[:5], 0o644); err != nil {
		t.Fatal(err)
	}

	path, err := testInstaller(client).Install(context.Background(), spec, dir, io.Discard)
	if err != nil {
		t.Fatal(err)
	}
	got, err := os.ReadFile(path)
	if err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(got, content) {
		t.Fatalf("resumed content = %q", got)
	}
}

func TestInstallRemovesChecksumMismatchAndRejectsInsufficientSpace(t *testing.T) {
	content := []byte("bad bytes")
	client := &http.Client{Transport: roundTripFunc(func(_ *http.Request) (*http.Response, error) {
		return response(http.StatusOK, make(http.Header), content), nil
	})}
	spec := testSpec("https://example.test/model", []byte("good data"))
	dir := t.TempDir()
	_, err := testInstaller(client).Install(context.Background(), spec, dir, io.Discard)
	if err == nil || !strings.Contains(err.Error(), "SHA-256") {
		t.Fatalf("Install() error = %v, want checksum error", err)
	}
	if _, err := os.Stat(filepath.Join(dir, spec.Filename+".partial")); !os.IsNotExist(err) {
		t.Fatalf("invalid partial remains: %v", err)
	}

	limited := Installer{
		Client:         client,
		AvailableSpace: func(string) (uint64, error) { return 1, nil },
	}
	_, err = limited.Install(context.Background(), testSpec("https://example.test/model", content), t.TempDir(), io.Discard)
	if err == nil || !strings.Contains(err.Error(), "not enough free space") {
		t.Fatalf("Install() error = %v, want free-space error", err)
	}
}

func TestInstallRejectsPartialSymlink(t *testing.T) {
	dir := t.TempDir()
	target := filepath.Join(t.TempDir(), "outside")
	if err := os.WriteFile(target, []byte("outside"), 0o644); err != nil {
		t.Fatal(err)
	}
	spec := testSpec("https://example.test/model", []byte("fixture"))
	if err := os.Symlink(target, filepath.Join(dir, spec.Filename+".partial")); err != nil {
		t.Fatal(err)
	}
	_, err := testInstaller(&http.Client{}).Install(context.Background(), spec, dir, io.Discard)
	if err == nil || !strings.Contains(err.Error(), "partial model is not a regular file") {
		t.Fatalf("Install() error = %v, want partial symlink rejection", err)
	}
	got, err := os.ReadFile(target)
	if err != nil {
		t.Fatal(err)
	}
	if string(got) != "outside" {
		t.Fatalf("symlink target was modified: %q", got)
	}
}

func TestDefaultModelMetadataIsPinned(t *testing.T) {
	spec, ok := Lookup(DefaultModelID)
	if !ok {
		t.Fatal("default model is not registered")
	}
	if !strings.Contains(spec.URL, "313447f257f7ebde0b968e4778feef774546ed81") {
		t.Fatalf("default model URL is not revision-pinned: %s", spec.URL)
	}
	if spec.Size != 19_771_509_664 || spec.SHA256 != "2de73110cb254cbf09b54b717578dadff12ef1194e7271527e68202f39ba4bfd" {
		t.Fatalf("default model integrity metadata = %#v", spec)
	}
}

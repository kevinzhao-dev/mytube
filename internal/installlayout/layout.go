package installlayout

import (
	"encoding/json"
	"fmt"
	"io"
	"os"
	"path/filepath"
)

const SchemaVersion = 2

type Layout struct {
	SchemaVersion     int    `json:"schemaVersion"`
	BrowserEntrypoint string `json:"browserEntrypoint"`
	BrowserDist       string `json:"browserDist"`
	Player            string `json:"player"`
	Translator        string `json:"translator"`
	TranslatorRunner  string `json:"translatorRunner"`
}

func ManifestPath(executablePath string) string {
	return executablePath + ".runtime.json"
}

func Load(executablePath string) (Layout, error) {
	manifestPath := ManifestPath(executablePath)
	file, err := os.Open(manifestPath)
	if err != nil {
		return Layout{}, fmt.Errorf("open manifest %q: %w", manifestPath, err)
	}
	defer file.Close()

	decoder := json.NewDecoder(file)
	decoder.DisallowUnknownFields()
	var layout Layout
	if err := decoder.Decode(&layout); err != nil {
		return Layout{}, fmt.Errorf("invalid manifest %q: %w", manifestPath, err)
	}
	var extra any
	if err := decoder.Decode(&extra); err != io.EOF {
		if err == nil {
			return Layout{}, fmt.Errorf("invalid manifest %q: contains multiple JSON values", manifestPath)
		}
		return Layout{}, fmt.Errorf("invalid manifest %q: %w", manifestPath, err)
	}
	if err := layout.Validate(); err != nil {
		return Layout{}, fmt.Errorf("invalid manifest %q: %w", manifestPath, err)
	}
	return layout, nil
}

func (layout Layout) Validate() error {
	if layout.SchemaVersion != SchemaVersion {
		return fmt.Errorf("schemaVersion must be %d, got %d", SchemaVersion, layout.SchemaVersion)
	}
	if err := validateRegularFile("browserEntrypoint", layout.BrowserEntrypoint, false); err != nil {
		return err
	}
	indexPath := filepath.Join(layout.BrowserDist, "index.html")
	if !filepath.IsAbs(layout.BrowserDist) {
		return fmt.Errorf("browserDist path %q must be absolute", layout.BrowserDist)
	}
	if err := validateRegularFile("browserDist/index.html", indexPath, false); err != nil {
		return err
	}
	if err := validateRegularFile("player", layout.Player, true); err != nil {
		return err
	}
	if err := validateRegularFile("translator", layout.Translator, true); err != nil {
		return err
	}
	if err := validateRegularFile("translatorRunner", layout.TranslatorRunner, true); err != nil {
		return err
	}
	return nil
}

func validateRegularFile(field, path string, executable bool) error {
	if !filepath.IsAbs(path) {
		return fmt.Errorf("%s path %q must be absolute", field, path)
	}
	info, err := os.Stat(path)
	if err != nil {
		return fmt.Errorf("%s path %q: %w", field, path, err)
	}
	if !info.Mode().IsRegular() {
		return fmt.Errorf("%s path %q must be a regular file", field, path)
	}
	if executable && info.Mode().Perm()&0o111 == 0 {
		return fmt.Errorf("%s path %q must be executable", field, path)
	}
	return nil
}

package runtimeconfig

import (
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"strings"
)

const SchemaVersion = 1

type Paths struct {
	ConfigFile string
	ModelsDir  string
}

type Config struct {
	SchemaVersion   int    `json:"schemaVersion"`
	LlamaServer     string `json:"llamaServer,omitempty"`
	LlamaModel      string `json:"llamaModel,omitempty"`
	TranslatorModel string `json:"translatorModel,omitempty"`
	WhisperCLI      string `json:"whisperCli,omitempty"`
	WhisperModel    string `json:"whisperModel,omitempty"`
	FFmpeg          string `json:"ffmpeg,omitempty"`
	Curl            string `json:"curl,omitempty"`
}

func ResolvePaths(home string, lookupEnv func(string) (string, bool)) (Paths, error) {
	if home == "" {
		return Paths{}, errors.New("home directory is empty")
	}
	configRoot := filepath.Join(home, ".config")
	if value, ok := lookupEnv("XDG_CONFIG_HOME"); ok && value != "" {
		if !filepath.IsAbs(value) {
			return Paths{}, fmt.Errorf("XDG_CONFIG_HOME must be absolute: %q", value)
		}
		configRoot = value
	}
	dataRoot := filepath.Join(home, ".local", "share")
	if value, ok := lookupEnv("XDG_DATA_HOME"); ok && value != "" {
		if !filepath.IsAbs(value) {
			return Paths{}, fmt.Errorf("XDG_DATA_HOME must be absolute: %q", value)
		}
		dataRoot = value
	}
	return Paths{
		ConfigFile: filepath.Join(configRoot, "mytube", "config.json"),
		ModelsDir:  filepath.Join(dataRoot, "mytube", "models"),
	}, nil
}

func Load(path string) (Config, error) {
	file, err := os.Open(path)
	if errors.Is(err, os.ErrNotExist) {
		return Config{SchemaVersion: SchemaVersion}, nil
	}
	if err != nil {
		return Config{}, fmt.Errorf("open config %q: %w", path, err)
	}
	defer file.Close()

	decoder := json.NewDecoder(file)
	decoder.DisallowUnknownFields()
	var config Config
	if err := decoder.Decode(&config); err != nil {
		return Config{}, fmt.Errorf("invalid config %q: %w", path, err)
	}
	var extra any
	if err := decoder.Decode(&extra); err != io.EOF {
		if err == nil {
			return Config{}, fmt.Errorf("invalid config %q: contains multiple JSON values", path)
		}
		return Config{}, fmt.Errorf("invalid config %q: %w", path, err)
	}
	if err := config.Validate(); err != nil {
		return Config{}, fmt.Errorf("invalid config %q: %w", path, err)
	}
	return config, nil
}

func Save(path string, config Config) error {
	config.SchemaVersion = SchemaVersion
	if err := config.Validate(); err != nil {
		return err
	}
	parent := filepath.Dir(path)
	if err := os.MkdirAll(parent, 0o700); err != nil {
		return fmt.Errorf("create config directory %q: %w", parent, err)
	}
	temporary, err := os.CreateTemp(parent, ".config-*.tmp")
	if err != nil {
		return fmt.Errorf("create temporary config: %w", err)
	}
	temporaryPath := temporary.Name()
	committed := false
	defer func() {
		_ = temporary.Close()
		if !committed {
			_ = os.Remove(temporaryPath)
		}
	}()
	if err := temporary.Chmod(0o600); err != nil {
		return fmt.Errorf("set temporary config permissions: %w", err)
	}
	encoder := json.NewEncoder(temporary)
	encoder.SetIndent("", "  ")
	if err := encoder.Encode(config); err != nil {
		return fmt.Errorf("write temporary config: %w", err)
	}
	if err := temporary.Sync(); err != nil {
		return fmt.Errorf("sync temporary config: %w", err)
	}
	if err := temporary.Close(); err != nil {
		return fmt.Errorf("close temporary config: %w", err)
	}
	if err := os.Rename(temporaryPath, path); err != nil {
		return fmt.Errorf("replace config %q: %w", path, err)
	}
	committed = true
	return nil
}

func (config Config) Validate() error {
	if config.SchemaVersion != SchemaVersion {
		return fmt.Errorf("schemaVersion must be %d, got %d", SchemaVersion, config.SchemaVersion)
	}
	for name, value := range map[string]string{
		"llamaServer":  config.LlamaServer,
		"llamaModel":   config.LlamaModel,
		"whisperCli":   config.WhisperCLI,
		"whisperModel": config.WhisperModel,
		"ffmpeg":       config.FFmpeg,
		"curl":         config.Curl,
	} {
		if value != "" && !filepath.IsAbs(value) {
			return fmt.Errorf("%s path %q must be absolute", name, value)
		}
	}
	if strings.ContainsAny(config.TranslatorModel, "\r\n") {
		return errors.New("translatorModel must not contain a newline")
	}
	return nil
}

var environmentFields = []struct {
	name  string
	value func(Config) string
}{
	{"LLAMA_SERVER", func(config Config) string { return config.LlamaServer }},
	{"LLAMA_MODEL", func(config Config) string { return config.LlamaModel }},
	{"TRANSLATOR_MODEL", func(config Config) string { return config.TranslatorModel }},
	{"WHISPER_CLI", func(config Config) string { return config.WhisperCLI }},
	{"WHISPER_MODEL", func(config Config) string { return config.WhisperModel }},
	{"FFMPEG", func(config Config) string { return config.FFmpeg }},
	{"CURL", func(config Config) string { return config.Curl }},
}

// ApplyEnvironment adds configured values only when the caller did not
// explicitly provide the corresponding environment variable.
func ApplyEnvironment(config Config, inherited []string) []string {
	present := make(map[string]struct{}, len(inherited))
	result := append([]string(nil), inherited...)
	for _, entry := range inherited {
		name, _, _ := strings.Cut(entry, "=")
		present[name] = struct{}{}
	}
	for _, field := range environmentFields {
		value := field.value(config)
		if value == "" {
			continue
		}
		if _, ok := present[field.name]; ok {
			continue
		}
		result = append(result, field.name+"="+value)
	}
	return result
}

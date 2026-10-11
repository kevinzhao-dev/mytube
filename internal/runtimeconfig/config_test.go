package runtimeconfig

import (
	"os"
	"path/filepath"
	"reflect"
	"strings"
	"testing"
)

func TestResolvePathsUsesPortableDefaultsAndXDGOverrides(t *testing.T) {
	home := filepath.Join(string(filepath.Separator), "Users", "person")
	got, err := ResolvePaths(home, func(string) (string, bool) { return "", false })
	if err != nil {
		t.Fatal(err)
	}
	want := Paths{
		ConfigFile: filepath.Join(home, ".config", "mytube", "config.json"),
		ModelsDir:  filepath.Join(home, ".local", "share", "mytube", "models"),
	}
	if got != want {
		t.Fatalf("ResolvePaths() = %#v, want %#v", got, want)
	}

	values := map[string]string{
		"XDG_CONFIG_HOME": filepath.Join(home, "configuration"),
		"XDG_DATA_HOME":   filepath.Join(home, "data"),
	}
	got, err = ResolvePaths(home, func(name string) (string, bool) {
		value, ok := values[name]
		return value, ok
	})
	if err != nil {
		t.Fatal(err)
	}
	if got.ConfigFile != filepath.Join(values["XDG_CONFIG_HOME"], "mytube", "config.json") ||
		got.ModelsDir != filepath.Join(values["XDG_DATA_HOME"], "mytube", "models") {
		t.Fatalf("ResolvePaths() with XDG = %#v", got)
	}
}

func TestResolvePathsRejectsRelativeXDGDirectories(t *testing.T) {
	_, err := ResolvePaths("/home/person", func(name string) (string, bool) {
		if name == "XDG_CONFIG_HOME" {
			return "relative", true
		}
		return "", false
	})
	if err == nil || !strings.Contains(err.Error(), "must be absolute") {
		t.Fatalf("ResolvePaths() error = %v", err)
	}
}

func TestSaveLoadAndApplyEnvironment(t *testing.T) {
	path := filepath.Join(t.TempDir(), "nested", "config.json")
	config := Config{
		LlamaServer:     "/opt/bin/llama-server",
		LlamaModel:      "/data/model.gguf",
		TranslatorModel: "model-local",
		WhisperCLI:      "/opt/bin/whisper-cli",
		WhisperModel:    "/data/whisper.bin",
		FFmpeg:          "/opt/bin/ffmpeg",
		Curl:            "/usr/bin/curl",
		TranslatorEndpoints: []TranslatorEndpoint{
			{Name: "spark", BaseURL: "http://dgx-spark:30000/v1", Model: "qwen38"},
			{Name: "lab", BaseURL: "https://lab.example:8443/v1"},
			{Name: LocalEndpointName},
		},
	}
	if err := Save(path, config); err != nil {
		t.Fatal(err)
	}
	info, err := os.Stat(path)
	if err != nil {
		t.Fatal(err)
	}
	if got := info.Mode().Perm(); got != 0o600 {
		t.Fatalf("config mode = %o, want 600", got)
	}
	loaded, err := Load(path)
	if err != nil {
		t.Fatal(err)
	}
	config.SchemaVersion = SchemaVersion
	if !reflect.DeepEqual(loaded, config) {
		t.Fatalf("Load() = %#v, want %#v", loaded, config)
	}

	inherited := []string{"PATH=/bin", "LLAMA_MODEL=/override.gguf"}
	got := ApplyEnvironment(loaded, inherited)
	want := []string{
		"PATH=/bin",
		"LLAMA_MODEL=/override.gguf",
		"LLAMA_SERVER=/opt/bin/llama-server",
		"TRANSLATOR_MODEL=model-local",
		"WHISPER_CLI=/opt/bin/whisper-cli",
		"WHISPER_MODEL=/data/whisper.bin",
		"FFMPEG=/opt/bin/ffmpeg",
		"CURL=/usr/bin/curl",
		"TRANSLATOR_ENDPOINTS=spark|http://dgx-spark:30000/v1|qwen38,lab|https://lab.example:8443/v1,local",
	}
	if !reflect.DeepEqual(got, want) {
		t.Fatalf("ApplyEnvironment() = %#v, want %#v", got, want)
	}
}

func TestLoadRejectsUnknownFieldsAndRelativePaths(t *testing.T) {
	for name, document := range map[string]string{
		"unknown":              `{"schemaVersion":1,"extra":true}`,
		"relative":             `{"schemaVersion":1,"llamaServer":"relative/server"}`,
		"endpoint without url": `{"schemaVersion":1,"translatorEndpoints":[{"name":"spark"}]}`,
		"endpoint credentials": `{"schemaVersion":1,"translatorEndpoints":[{"name":"spark","baseUrl":"http://u:p@spark/v1"}]}`,
		"endpoint scheme":      `{"schemaVersion":1,"translatorEndpoints":[{"name":"spark","baseUrl":"ftp://spark/v1"}]}`,
		"local with url":       `{"schemaVersion":1,"translatorEndpoints":[{"name":"local","baseUrl":"http://spark/v1"}]}`,
		"duplicate endpoint":   `{"schemaVersion":1,"translatorEndpoints":[{"name":"local"},{"name":"local"}]}`,
		"endpoint model comma": `{"schemaVersion":1,"translatorEndpoints":[{"name":"s","baseUrl":"http://s/v1","model":"a,b"}]}`,
	} {
		t.Run(name, func(t *testing.T) {
			path := filepath.Join(t.TempDir(), "config.json")
			if err := os.WriteFile(path, []byte(document), 0o600); err != nil {
				t.Fatal(err)
			}
			if _, err := Load(path); err == nil {
				t.Fatal("Load() succeeded, want error")
			}
		})
	}
}

func TestParseTranslatorEndpointsRoundTripsRunnerFormat(t *testing.T) {
	endpoints, err := ParseTranslatorEndpoints(" spark|http://dgx-spark:30000/v1/|qwen38 , local")
	if err != nil {
		t.Fatal(err)
	}
	want := []TranslatorEndpoint{
		{Name: "spark", BaseURL: "http://dgx-spark:30000/v1", Model: "qwen38"},
		{Name: LocalEndpointName},
	}
	if !reflect.DeepEqual(endpoints, want) {
		t.Fatalf("ParseTranslatorEndpoints() = %#v, want %#v", endpoints, want)
	}
	if got := FormatTranslatorEndpoints(endpoints); got != "spark|http://dgx-spark:30000/v1|qwen38,local" {
		t.Fatalf("FormatTranslatorEndpoints() = %q", got)
	}
	if endpoints, err := ParseTranslatorEndpoints(""); err != nil || endpoints != nil {
		t.Fatalf("ParseTranslatorEndpoints(\"\") = %#v, %v; want nil, nil", endpoints, err)
	}
	for _, invalid := range []string{"spark", "local|http://x/v1", "a|http://x/v1|m|extra", "a|http://x/v1?k=v", "bad name|http://x/v1"} {
		if _, err := ParseTranslatorEndpoints(invalid); err == nil {
			t.Fatalf("ParseTranslatorEndpoints(%q) succeeded, want error", invalid)
		}
	}
}

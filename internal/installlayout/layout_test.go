package installlayout

import (
	"os"
	"path/filepath"
	"strings"
	"testing"
)

func TestManifestPath(t *testing.T) {
	if got, want := ManifestPath("/prefix/bin/mytube"), "/prefix/bin/mytube.runtime.json"; got != want {
		t.Fatalf("ManifestPath() = %q, want %q", got, want)
	}
}

func TestLoad(t *testing.T) {
	tests := []struct {
		name     string
		manifest string
		mutate   func(t *testing.T, paths fixturePaths)
		wantErr  string
	}{
		{name: "loads valid manifest"},
		{name: "rejects malformed JSON", manifest: "{", wantErr: "invalid"},
		{name: "rejects unsupported schema", manifest: `{"schemaVersion":1,"browserEntrypoint":"ENTRY","browserDist":"DIST","player":"PLAYER","translator":"TRANSLATOR","translatorRunner":"RUNNER"}`, wantErr: "schemaVersion"},
		{name: "rejects relative artifact path", manifest: `{"schemaVersion":2,"browserEntrypoint":"relative/server.mjs","browserDist":"DIST","player":"PLAYER","translator":"TRANSLATOR","translatorRunner":"RUNNER"}`, wantErr: "browserEntrypoint"},
		{name: "rejects missing entrypoint", mutate: func(t *testing.T, paths fixturePaths) { os.Remove(paths.entrypoint) }, wantErr: "browserEntrypoint"},
		{name: "rejects missing index", mutate: func(t *testing.T, paths fixturePaths) { os.Remove(paths.index) }, wantErr: "browserDist"},
		{name: "rejects non executable player", mutate: func(t *testing.T, paths fixturePaths) { os.Chmod(paths.player, 0o644) }, wantErr: "player"},
		{name: "rejects missing translator", mutate: func(t *testing.T, paths fixturePaths) { os.Remove(paths.translator) }, wantErr: "translator"},
		{name: "rejects relative translator", manifest: `{"schemaVersion":2,"browserEntrypoint":"ENTRY","browserDist":"DIST","player":"PLAYER","translator":"relative/video-translator","translatorRunner":"RUNNER"}`, wantErr: "translator"},
		{name: "rejects non regular translator", mutate: func(t *testing.T, paths fixturePaths) { os.Remove(paths.translator); os.Mkdir(paths.translator, 0o755) }, wantErr: "translator"},
		{name: "rejects non executable translator", mutate: func(t *testing.T, paths fixturePaths) { os.Chmod(paths.translator, 0o644) }, wantErr: "translator"},
		{name: "rejects missing translator runner", mutate: func(t *testing.T, paths fixturePaths) { os.Remove(paths.translatorRunner) }, wantErr: "translatorRunner"},
		{name: "rejects relative translator runner", manifest: `{"schemaVersion":2,"browserEntrypoint":"ENTRY","browserDist":"DIST","player":"PLAYER","translator":"TRANSLATOR","translatorRunner":"relative/run.sh"}`, wantErr: "translatorRunner"},
		{name: "rejects non regular translator runner", mutate: func(t *testing.T, paths fixturePaths) {
			os.Remove(paths.translatorRunner)
			os.Mkdir(paths.translatorRunner, 0o755)
		}, wantErr: "translatorRunner"},
		{name: "rejects non executable translator runner", mutate: func(t *testing.T, paths fixturePaths) { os.Chmod(paths.translatorRunner, 0o644) }, wantErr: "translatorRunner"},
		{name: "rejects unknown field", manifest: `{"schemaVersion":2,"browserEntrypoint":"ENTRY","browserDist":"DIST","player":"PLAYER","translator":"TRANSLATOR","translatorRunner":"RUNNER","extra":true}`, wantErr: "unknown field"},
		{name: "rejects second JSON value", manifest: "{\"schemaVersion\":2,\"browserEntrypoint\":\"ENTRY\",\"browserDist\":\"DIST\",\"player\":\"PLAYER\",\"translator\":\"TRANSLATOR\",\"translatorRunner\":\"RUNNER\"}\n{}", wantErr: "multiple JSON values"},
	}

	for _, tt := range tests {
		t.Run(tt.name, func(t *testing.T) {
			paths := makeFixture(t)
			manifest := tt.manifest
			if manifest == "" {
				manifest = paths.manifest()
			} else {
				manifest = strings.NewReplacer(
					"ENTRY", paths.entrypoint,
					"DIST", paths.dist,
					"PLAYER", paths.player,
					"TRANSLATOR", paths.translator,
					"RUNNER", paths.translatorRunner,
				).Replace(manifest)
			}
			if err := os.WriteFile(ManifestPath(paths.executable), []byte(manifest), 0o644); err != nil {
				t.Fatal(err)
			}
			if tt.mutate != nil {
				tt.mutate(t, paths)
			}

			got, err := Load(paths.executable)
			if tt.wantErr != "" {
				if err == nil || !strings.Contains(err.Error(), tt.wantErr) {
					t.Fatalf("Load() error = %v, want containing %q", err, tt.wantErr)
				}
				return
			}
			if err != nil {
				t.Fatalf("Load() error = %v", err)
			}
			if got != (Layout{
				SchemaVersion:     2,
				BrowserEntrypoint: paths.entrypoint,
				BrowserDist:       paths.dist,
				Player:            paths.player,
				Translator:        paths.translator,
				TranslatorRunner:  paths.translatorRunner,
			}) {
				t.Fatalf("Load() = %#v", got)
			}
		})
	}
}

type fixturePaths struct {
	executable, entrypoint, dist, player, translator, translatorRunner, index string
}

func (p fixturePaths) manifest() string {
	return `{"schemaVersion":2,"browserEntrypoint":"` + p.entrypoint + `","browserDist":"` + p.dist + `","player":"` + p.player + `","translator":"` + p.translator + `","translatorRunner":"` + p.translatorRunner + `"}`
}

func makeFixture(t *testing.T) fixturePaths {
	t.Helper()
	prefix := t.TempDir()
	paths := fixturePaths{
		executable: filepath.Join(prefix, "bin", "mytube"),
		player:     filepath.Join(prefix, "bin", "pp"),
		translator: filepath.Join(prefix, "libexec", "mytube", "video-translator"),
		translatorRunner: filepath.Join(
			prefix, "libexec", "mytube", "translator", "run.sh",
		),
		entrypoint: filepath.Join(prefix, "libexec", "mytube", "browser", "src", "server", "server.mjs"),
		dist:       filepath.Join(prefix, "share", "mytube", "web"),
		index:      filepath.Join(prefix, "share", "mytube", "web", "index.html"),
	}
	for _, path := range []string{
		paths.executable,
		paths.player,
		paths.translator,
		paths.translatorRunner,
		paths.entrypoint,
		paths.index,
	} {
		if err := os.MkdirAll(filepath.Dir(path), 0o755); err != nil {
			t.Fatal(err)
		}
		if err := os.WriteFile(path, []byte("fixture"), 0o755); err != nil {
			t.Fatal(err)
		}
	}
	return paths
}

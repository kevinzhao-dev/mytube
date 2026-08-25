package pp

import (
	"fmt"
	"os"
	"os/exec"
	"path/filepath"
	"testing"
)

type trashScriptScenario struct {
	fileInfoLua         string
	subprocessResultLua string
	assertions          string
}

func runTrashScriptScenario(t *testing.T, scenario trashScriptScenario) {
	t.Helper()
	if scenario.subprocessResultLua == "" {
		scenario.subprocessResultLua = `return {status = 0}`
	}
	luajit, err := exec.LookPath("luajit")
	if err != nil {
		t.Skip("luajit is required for generated mpv Lua behavior tests")
	}

	browserScript, cleanup, err := WriteTempBrowserScript()
	if err != nil {
		t.Fatal(err)
	}
	defer cleanup()

	harness := fmt.Sprintf(`
local handlers = {}
local commands = {}
local trash_script = nil
local mp = {
  create_osd_overlay = function() return {update = function() end, remove = function() end} end,
  register_script_message = function(name, handler) handlers[name] = handler end,
  get_time = function() return 1 end,
  get_property = function(name)
    if name == "path" then return "/videos/video.mp4" end
    if name == "working-directory" then return "/videos" end
    return nil
  end,
  get_property_number = function(name, default)
    if name == "playlist-pos" then return 0 end
    if name == "playlist-count" then return 2 end
    return default
  end,
  get_property_native = function() return {} end,
  osd_message = function() end,
  commandv = function(...) table.insert(commands, {...}) end,
  remove_key_binding = function() end,
  add_forced_key_binding = function() end,
  command_native_async = function() end,
}
local utils = {
  join_path = function(left, right) return left .. "/" .. right end,
  file_info = function(path) %s end,
  subprocess = function(request)
    trash_script = request.args[3]
    %s
  end,
}
package.preload["mp"] = function() return mp end
package.preload["mp.utils"] = function() return utils end
dofile(%q)
handlers["pp_trash_current"]()
handlers["pp_trash_current"]()
%s
`, scenario.fileInfoLua, scenario.subprocessResultLua, browserScript, scenario.assertions)

	harnessPath := filepath.Join(t.TempDir(), "trash_scenario.lua")
	if err := os.WriteFile(harnessPath, []byte(harness), 0o600); err != nil {
		t.Fatal(err)
	}
	command := exec.Command(luajit, harnessPath)
	if output, err := command.CombinedOutput(); err != nil {
		t.Fatalf("generated browser script scenario failed: %v\n%s", err, output)
	}
}

func TestBrowserScriptTrashesExactMatchingSubtitleWithVideo(t *testing.T) {
	runTrashScriptScenario(t, trashScriptScenario{
		fileInfoLua: `if path == "/videos/video.srt" then return {is_file = true} end return nil`,
		assertions: `
assert(string.find(trash_script, 'POSIX file "/videos/video.mp4"', 1, true))
assert(string.find(trash_script, 'POSIX file "/videos/video.srt"', 1, true))
assert(not string.find(trash_script, "/videos/video.ja.srt", 1, true))
assert(commands[1][1] == "playlist-remove")
`,
	})
}

func TestBrowserScriptTrashesVideoAloneWithoutMatchingSubtitle(t *testing.T) {
	runTrashScriptScenario(t, trashScriptScenario{
		fileInfoLua: `return nil`,
		assertions: `
assert(string.find(trash_script, 'POSIX file "/videos/video.mp4"', 1, true))
assert(not string.find(trash_script, "/videos/video.srt", 1, true))
assert(commands[1][1] == "playlist-remove")
`,
	})
}

func TestBrowserScriptIgnoresSuffixVariantSubtitle(t *testing.T) {
	runTrashScriptScenario(t, trashScriptScenario{
		fileInfoLua: `if path == "/videos/video.ja.srt" then return {is_file = true} end return nil`,
		assertions: `
assert(not string.find(trash_script, "/videos/video.ja.srt", 1, true))
assert(not string.find(trash_script, "/videos/video.srt", 1, true))
`,
	})
}

func TestBrowserScriptKeepsPlaylistWhenTrashFails(t *testing.T) {
	runTrashScriptScenario(t, trashScriptScenario{
		fileInfoLua:         `return nil`,
		subprocessResultLua: `return {status = 1}`,
		assertions:          `assert(#commands == 0)`,
	})
}

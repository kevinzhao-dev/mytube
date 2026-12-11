import test from "node:test";
import assert from "node:assert/strict";
import { detectAudioOutput, parseAudioOutput } from "../src/server/audioOutput.mjs";

const profile = (items) => ({ SPAudioDataType: [{ _items: items }] });
const output = (name, extra = {}) => ({ _name: name, coreaudio_default_audio_output_device: "spaudio_yes", ...extra });
const legacyOutput = (name, extra = {}) => ({ _name: name, spaudio_default_output_device: "spaudio_yes", ...extra });

test("built-in speakers stay muted even with inactive AirPods connected", () => {
  const result = parseAudioOutput(profile([
    { _name: "Odyssey G80SH", coreaudio_default_audio_system_device: "spaudio_yes", coreaudio_output_source: "spaudio_default" },
    { _name: "User's AirPods Pro", coreaudio_default_audio_input_device: "spaudio_yes", coreaudio_input_source: "spaudio_default" },
    output("MacBook Pro的揚聲器", { coreaudio_output_source: "MacBook Pro的揚聲器" })
  ]));
  assert.deepEqual(result, { name: "MacBook Pro的揚聲器", kind: "speakers", defaultMute: true });
});

test("active AirPods and wired headphone output sources start with sound", () => {
  const realMacProfile = profile([
    { _name: "Odyssey G80SH", coreaudio_default_audio_system_device: "spaudio_yes", coreaudio_output_source: "spaudio_default" },
    { _name: "MacBook Pro的揚聲器", coreaudio_output_source: "MacBook Pro的揚聲器" },
    { _name: "User's AirPods Pro", coreaudio_default_audio_input_device: "spaudio_yes", coreaudio_input_source: "spaudio_default" },
    output("User's AirPods Pro", { coreaudio_output_source: "spaudio_default" })
  ]);
  assert.deepEqual(parseAudioOutput(realMacProfile), {
    name: "User's AirPods Pro",
    kind: "headphones",
    defaultMute: false
  });

  for (const device of [
    output("Built-in Output", { coreaudio_output_source: "Headphones" }),
    output("External Headphones"),
    legacyOutput("Legacy AirPods Pro"),
    legacyOutput("Legacy Output", { spaudio_output_source: "Headphones" })
  ]) {
    assert.equal(parseAudioOutput(profile([device])).defaultMute, false);
  }
});

test("Bluetooth speakers, unknown devices, and missing default outputs remain muted", () => {
  for (const device of [output("Bluetooth Speaker"), output("USB Audio"), { _name: "AirPods" }]) {
    assert.equal(parseAudioOutput(profile([device])).defaultMute, true);
  }
  assert.equal(parseAudioOutput({}).defaultMute, true);
});

test("detection invokes the macOS audio profiler and safely handles failures", async () => {
  const result = await detectAudioOutput({ platform: "darwin", execFileFn: async (command, args, options) => {
    assert.equal(command, "/usr/sbin/system_profiler");
    assert.deepEqual(args, ["SPAudioDataType", "-json"]);
    assert.ok(options.timeout > 0);
    return { stdout: JSON.stringify(profile([output("AirPods")])) };
  } });
  assert.equal(result.defaultMute, false);
  for (const execFileFn of [async () => { throw new Error("timeout"); }, async () => ({ stdout: "invalid JSON" })]) {
    assert.equal((await detectAudioOutput({ platform: "darwin", execFileFn })).defaultMute, true);
  }
  assert.equal((await detectAudioOutput({ platform: "linux", execFileFn: () => assert.fail("unsupported platform must not run a command") })).defaultMute, true);
});

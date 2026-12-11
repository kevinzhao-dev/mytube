import { execFile } from "node:child_process";
import { promisify } from "node:util";

const execFileAsync = promisify(execFile);
const UNKNOWN_OUTPUT = Object.freeze({ name: "Unknown output", kind: "unknown", defaultMute: true });

function isDefaultOutputDevice(item) {
  return (
    item?.coreaudio_default_audio_output_device === "spaudio_yes" ||
    item?.spaudio_default_output_device === "spaudio_yes"
  );
}

export function parseAudioOutput(profile) {
  function findDefault(items) {
    for (const item of items || []) {
      if (isDefaultOutputDevice(item)) return item;
      const nested = findDefault(item._items);
      if (nested) return nested;
    }
    return null;
  }

  const device = findDefault(profile?.SPAudioDataType);
  if (!device) return { ...UNKNOWN_OUTPUT };
  const name = device._name || "Unknown output";
  // Only the active output matters: connected but inactive headphones must not unmute speakers.
  const outputSource = device.coreaudio_output_source || device.spaudio_output_source || "";
  const description = `${name} ${outputSource}`;
  const headphones = /airpods|earpods|headphones?|headsets?|earbuds?|耳機|耳机/i.test(description);
  const speakers = /speakers?|揚聲器|扬声器|喇叭/i.test(description);
  const kind = headphones ? "headphones" : speakers ? "speakers" : "unknown";
  return { name, kind, defaultMute: kind !== "headphones" };
}

export async function detectAudioOutput({ platform = process.platform, execFileFn = execFileAsync } = {}) {
  if (platform !== "darwin") return { ...UNKNOWN_OUTPUT };
  try {
    const { stdout } = await execFileFn("/usr/sbin/system_profiler", ["SPAudioDataType", "-json"], {
      timeout: 3000,
      maxBuffer: 1024 * 1024,
      env: { ...process.env, LANG: "en_US.UTF-8", LC_ALL: "en_US.UTF-8" }
    });
    return parseAudioOutput(JSON.parse(stdout));
  } catch {
    return { ...UNKNOWN_OUTPUT };
  }
}

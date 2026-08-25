import fs from "node:fs";
import path from "node:path";

const [outputPath, browserEntrypoint, browserDist, player, translator, translatorRunner] =
  process.argv.slice(2);
const values = { outputPath, browserEntrypoint, browserDist, player, translator, translatorRunner };

for (const [name, value] of Object.entries(values)) {
  if (!value) throw new Error(`missing ${name}`);
  if (!path.isAbsolute(value)) throw new Error(`${name} must be absolute: ${value}`);
}

fs.writeFileSync(outputPath, `${JSON.stringify({
  schemaVersion: 2,
  browserEntrypoint,
  browserDist,
  player,
  translator,
  translatorRunner
}, null, 2)}\n`, { mode: 0o644 });

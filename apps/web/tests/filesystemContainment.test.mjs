import assert from "node:assert/strict";
import fs from "node:fs/promises";
import os from "node:os";
import path from "node:path";
import test from "node:test";

import {
  CAPTURED_CONTAINMENT_POLICY,
  captureLibraryContainment,
  revalidateLibraryContainment
} from "../src/server/filesystemContainment.mjs";

async function fixture() {
  const parent = await fs.mkdtemp(path.join(os.tmpdir(), "mytube-containment-"));
  const libraryRoot = path.join(parent, "library");
  const outsideRoot = path.join(parent, "library-evil");
  await fs.mkdir(path.join(libraryRoot, "nested"), { recursive: true });
  await fs.mkdir(outsideRoot, { recursive: true });
  const inputPath = path.join(libraryRoot, "nested", "clip.mp4");
  await fs.writeFile(inputPath, "video");
  return { parent, libraryRoot, outsideRoot, inputPath };
}

test("captureLibraryContainment records canonical paths and lossless decimal identities", async () => {
  const { libraryRoot, inputPath } = await fixture();

  const contract = await captureLibraryContainment({ libraryRoot, inputPath });

  assert.deepEqual(contract, {
    policy: CAPTURED_CONTAINMENT_POLICY,
    logicalInputPath: inputPath,
    canonicalInputPath: await fs.realpath(inputPath),
    permittedLibraryRoot: await fs.realpath(libraryRoot),
    permittedLibraryRootDevice: (await fs.stat(libraryRoot, { bigint: true })).dev.toString(),
    permittedLibraryRootInode: (await fs.stat(libraryRoot, { bigint: true })).ino.toString(),
    inputDevice: (await fs.stat(inputPath, { bigint: true })).dev.toString(),
    inputInode: (await fs.stat(inputPath, { bigint: true })).ino.toString()
  });
});

test("captureLibraryContainment rejects a root prefix alias", async () => {
  const { libraryRoot, outsideRoot } = await fixture();
  const outsideInput = path.join(outsideRoot, "clip.mp4");
  await fs.writeFile(outsideInput, "outside");

  await assert.rejects(
    captureLibraryContainment({ libraryRoot, inputPath: outsideInput }),
    (error) => {
      assert.equal(error.category, "input_outside_library");
      assert.match(error.message, /outside the active library root/i);
      return true;
    }
  );
});

test("captureLibraryContainment rejects an in-root symlink that resolves outside", async () => {
  const { libraryRoot, outsideRoot } = await fixture();
  const outsideInput = path.join(outsideRoot, "outside.mp4");
  const symlinkInput = path.join(libraryRoot, "outside.mp4");
  await fs.writeFile(outsideInput, "outside");
  await fs.symlink(outsideInput, symlinkInput);

  await assert.rejects(
    captureLibraryContainment({ libraryRoot, inputPath: symlinkInput }),
    (error) => error.category === "input_outside_library"
  );
});

test("revalidateLibraryContainment detects a parent swapped to an outside symlink", async () => {
  const { libraryRoot, outsideRoot, inputPath } = await fixture();
  const contract = await captureLibraryContainment({ libraryRoot, inputPath });
  const originalDirectory = path.dirname(inputPath);
  const movedDirectory = path.join(outsideRoot, "moved-nested");
  await fs.rename(originalDirectory, movedDirectory);
  await fs.symlink(movedDirectory, originalDirectory);

  await assert.rejects(
    revalidateLibraryContainment(contract),
    (error) => {
      assert.equal(error.category, "input_outside_library");
      return true;
    }
  );
});

test("revalidateLibraryContainment detects an inode replacement at the same path", async () => {
  const { libraryRoot, inputPath } = await fixture();
  const contract = await captureLibraryContainment({ libraryRoot, inputPath });
  await fs.rename(inputPath, `${inputPath}.old`);
  await fs.writeFile(inputPath, "replacement");

  await assert.rejects(
    revalidateLibraryContainment(contract),
    (error) => {
      assert.equal(error.category, "input_changed");
      assert.match(error.message, /changed or moved/i);
      return true;
    }
  );
});

test("revalidateLibraryContainment detects replacement of the permitted root inode", async () => {
  const { parent, libraryRoot, inputPath } = await fixture();
  const contract = await captureLibraryContainment({ libraryRoot, inputPath });
  const originalRoot = path.join(parent, "library-original");
  await fs.rename(libraryRoot, originalRoot);
  await fs.mkdir(path.join(libraryRoot, "nested"), { recursive: true });
  await fs.writeFile(path.join(libraryRoot, "nested", "clip.mp4"), "replacement");

  await assert.rejects(
    revalidateLibraryContainment(contract),
    (error) => {
      assert.equal(error.category, "library_root_changed");
      assert.match(error.message, /library root changed/i);
      return true;
    }
  );
});

test("captureLibraryContainment rejects a differently cased logical root alias when supported", async (t) => {
  const parent = await fs.mkdtemp(path.join(os.tmpdir(), "mytube-containment-case-"));
  const libraryRoot = path.join(parent, "CaseLibrary");
  const inputPath = path.join(libraryRoot, "clip.mp4");
  await fs.mkdir(libraryRoot);
  await fs.writeFile(inputPath, "video");
  const caseAlias = path.join(parent, "caselibrary", "clip.mp4");
  try {
    await fs.realpath(caseAlias);
  } catch {
    t.skip("filesystem does not support case aliases");
    return;
  }

  await assert.rejects(
    captureLibraryContainment({ libraryRoot, inputPath: caseAlias }),
    (error) => error.category === "input_outside_library"
  );
});

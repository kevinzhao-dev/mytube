import fs from "node:fs/promises";
import path from "node:path";

export const CAPTURED_CONTAINMENT_POLICY = "canonical-v1";

const CATEGORY_DETAILS = Object.freeze({
  input_outside_library: {
    code: "TRANSLATION_INPUT_OUTSIDE_LIBRARY",
    message: "Video path resolves outside the active library root."
  },
  input_changed: {
    code: "TRANSLATION_INPUT_CHANGED",
    message: "Video changed or moved. Refresh the library and try again."
  },
  library_root_changed: {
    code: "TRANSLATION_LIBRARY_ROOT_CHANGED",
    message: "Translation library root changed. Restart the Browser and try again."
  }
});

export class TranslationContainmentError extends Error {
  constructor(category, { cause } = {}) {
    const details = CATEGORY_DETAILS[category];
    if (!details) throw new Error(`Unknown translation containment category: ${category}`);
    super(details.message, cause === undefined ? undefined : { cause });
    this.name = "TranslationContainmentError";
    this.category = category;
    this.code = details.code;
  }
}

function isSameOrDescendant(rootPath, candidatePath) {
  const relative = path.relative(path.resolve(rootPath), path.resolve(candidatePath));
  return relative === "" || (
    relative !== ".."
    && !relative.startsWith(`..${path.sep}`)
    && !path.isAbsolute(relative)
  );
}

function identityOf(stats) {
  return {
    device: stats.dev.toString(),
    inode: stats.ino.toString()
  };
}

async function readCanonicalRoot(rootPath) {
  try {
    const canonicalPath = await fs.realpath(rootPath);
    const stats = await fs.stat(canonicalPath, { bigint: true });
    if (!stats.isDirectory()) throw new Error("library root is not a directory");
    return { canonicalPath, ...identityOf(stats) };
  } catch (error) {
    throw new TranslationContainmentError("library_root_changed", { cause: error });
  }
}

async function readCanonicalInput(inputPath) {
  try {
    const canonicalPath = await fs.realpath(inputPath);
    const stats = await fs.stat(canonicalPath, { bigint: true });
    if (!stats.isFile()) throw new Error("input is not a regular file");
    return { canonicalPath, ...identityOf(stats) };
  } catch (error) {
    throw new TranslationContainmentError("input_changed", { cause: error });
  }
}

export async function captureLibraryContainment({ libraryRoot, inputPath }) {
  const logicalRoot = path.resolve(libraryRoot);
  const logicalInputPath = path.resolve(inputPath);
  if (!isSameOrDescendant(logicalRoot, logicalInputPath)) {
    throw new TranslationContainmentError("input_outside_library");
  }

  const root = await readCanonicalRoot(logicalRoot);
  const input = await readCanonicalInput(logicalInputPath);
  if (!isSameOrDescendant(root.canonicalPath, input.canonicalPath)) {
    throw new TranslationContainmentError("input_outside_library");
  }

  return Object.freeze({
    policy: CAPTURED_CONTAINMENT_POLICY,
    logicalInputPath,
    canonicalInputPath: input.canonicalPath,
    permittedLibraryRoot: root.canonicalPath,
    permittedLibraryRootDevice: root.device,
    permittedLibraryRootInode: root.inode,
    inputDevice: input.device,
    inputInode: input.inode
  });
}

export async function revalidateLibraryContainment(contract) {
  if (contract?.policy !== CAPTURED_CONTAINMENT_POLICY) {
    throw new TranslationContainmentError("input_changed");
  }

  const root = await readCanonicalRoot(contract.permittedLibraryRoot);
  if (
    root.canonicalPath !== contract.permittedLibraryRoot
    || root.device !== contract.permittedLibraryRootDevice
    || root.inode !== contract.permittedLibraryRootInode
  ) {
    throw new TranslationContainmentError("library_root_changed");
  }

  const input = await readCanonicalInput(contract.logicalInputPath);
  if (!isSameOrDescendant(root.canonicalPath, input.canonicalPath)) {
    throw new TranslationContainmentError("input_outside_library");
  }
  if (
    input.canonicalPath !== contract.canonicalInputPath
    || input.device !== contract.inputDevice
    || input.inode !== contract.inputInode
  ) {
    throw new TranslationContainmentError("input_changed");
  }
  return contract;
}

import fs from "node:fs/promises";
import path from "node:path";

export class PathContainmentError extends Error {
  constructor(message, { cause } = {}) {
    super(message, cause === undefined ? undefined : { cause });
    this.name = "PathContainmentError";
    this.code = "PATH_CONTAINMENT";
  }
}

export function isInsideRoot(root, candidate) {
  const resolvedRoot = path.resolve(root);
  const resolvedCandidate = path.resolve(candidate);
  const relative = path.relative(resolvedRoot, resolvedCandidate);
  return relative === "" || (!relative.startsWith("..") && !path.isAbsolute(relative));
}

export function toRelativePath(root, candidate) {
  return path.relative(path.resolve(root), path.resolve(candidate)).split(path.sep).join("/");
}

export function fromRelativePath(root, relativePath = ".") {
  return path.resolve(root, relativePath);
}

export async function assertContainedDirectory(root, candidate, missingMessage = "Folder does not exist.") {
  const logicalRoot = path.resolve(root);
  const logicalCandidate = path.resolve(candidate);
  if (!isInsideRoot(logicalRoot, logicalCandidate)) {
    throw new PathContainmentError("Folder path is outside the active library root.");
  }

  let canonicalRoot;
  let canonicalCandidate;
  try {
    [canonicalRoot, canonicalCandidate] = await Promise.all([
      fs.realpath(logicalRoot),
      fs.realpath(logicalCandidate)
    ]);
  } catch (error) {
    if (error?.code === "ENOENT") throw new Error(missingMessage, { cause: error });
    throw new PathContainmentError("Unable to verify the folder path inside the active library root.", { cause: error });
  }
  if (!isInsideRoot(canonicalRoot, canonicalCandidate)) {
    throw new PathContainmentError("Folder path resolves outside the active library root.");
  }

  const relative = path.relative(logicalRoot, logicalCandidate);
  let current = logicalRoot;
  for (const component of relative.split(path.sep).filter(Boolean)) {
    current = path.join(current, component);
    const stats = await fs.lstat(current);
    if (stats.isSymbolicLink()) {
      throw new PathContainmentError("Folder path must not contain symlinks.");
    }
  }
  const stats = await fs.stat(logicalCandidate);
  if (!stats.isDirectory()) throw new Error(missingMessage);
  return logicalCandidate;
}

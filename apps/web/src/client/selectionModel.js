export function toggleSelection(selectedIds, id, selected) {
  const next = new Set(selectedIds);
  if (!id) return next;
  if (selected) {
    next.add(id);
  } else {
    next.delete(id);
  }
  return next;
}

export function selectVisibleVideos(videos = []) {
  return new Set(videos.map((video) => video.id).filter(Boolean));
}

export function visibleSelectedIds(selectedIds, videos = []) {
  const selected = selectedIds instanceof Set ? selectedIds : new Set(selectedIds || []);
  return videos.map((video) => video.id).filter((id) => id && selected.has(id));
}

export function buildChildFolderPath(parentDir, folderName) {
  const parent = typeof parentDir === "string" && parentDir.trim() ? parentDir.trim() : ".";
  const name = typeof folderName === "string" ? folderName.trim() : "";
  if (!name || name === "." || name === ".." || name.includes("/") || name.includes("\\")) return "";
  return parent === "." ? name : `${parent}/${name}`;
}

function isDirectChildFolder(relativePath, currentDir) {
  if (!relativePath || relativePath === currentDir) return false;
  if (currentDir === ".") return !relativePath.includes("/");
  if (!relativePath.startsWith(`${currentDir}/`)) return false;
  return !relativePath.slice(currentDir.length + 1).includes("/");
}

function normalizeFolderChoice(folder) {
  if (!folder?.relativePath) return null;
  return {
    label: folder.displayName || folder.relativePath.split("/").at(-1) || folder.relativePath,
    relativePath: folder.relativePath
  };
}

export function buildMoveDestinations({ currentDir = ".", folders = [], allFolders = [] } = {}) {
  const normalizedDir = currentDir || ".";
  const directSource = folders.length
    ? folders
    : allFolders.filter((folder) => isDirectChildFolder(folder.relativePath, normalizedDir));
  const directFolders = directSource
    .map(normalizeFolderChoice)
    .filter(Boolean)
    .sort((a, b) => a.label.localeCompare(b.label));
  const usedPaths = new Set([normalizedDir, ...directFolders.map((folder) => folder.relativePath)]);
  const destinations = directFolders.map((folder) => ({ ...folder, group: "Subfolders" }));

  if (normalizedDir !== ".") {
    destinations.push({ label: "Root", relativePath: ".", group: "Common" });
  }

  const otherFolders = allFolders
    .map(normalizeFolderChoice)
    .filter((folder) => folder && !usedPaths.has(folder.relativePath))
    .sort((a, b) => a.label.localeCompare(b.label))
    .map((folder) => ({ ...folder, group: "Other folders" }));

  return [...destinations, ...otherFolders];
}

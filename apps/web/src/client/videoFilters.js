export const SORT_ORDERS = {
  LATEST: "latest",
  NAME: "name"
};

function safeTime(value) {
  const time = Date.parse(value || "");
  return Number.isFinite(time) ? time : 0;
}

function sortFolders(folders, sortOrder) {
  return [...folders].sort((a, b) => {
    if (sortOrder === SORT_ORDERS.NAME) return a.displayName.localeCompare(b.displayName);
    const latestA = safeTime(a.latestModifiedTime);
    const latestB = safeTime(b.latestModifiedTime);
    if (latestA !== latestB) return latestB - latestA;
    return a.displayName.localeCompare(b.displayName);
  });
}

function sortVideos(videos, sortOrder) {
  return [...videos].sort((a, b) => {
    if (sortOrder === SORT_ORDERS.NAME) return a.fileName.localeCompare(b.fileName);
    const latestA = safeTime(a.modifiedTime);
    const latestB = safeTime(b.modifiedTime);
    if (latestA !== latestB) return latestB - latestA;
    return a.fileName.localeCompare(b.fileName);
  });
}

export function filterFavoriteVideos(videos = [], { sortOrder = SORT_ORDERS.LATEST } = {}) {
  return sortVideos(videos.filter((video) => video.favorite), sortOrder);
}

function isInCurrentTree(parentDir, currentDir) {
  if (currentDir === ".") return true;
  return parentDir === currentDir || parentDir.startsWith(`${currentDir}/`);
}

function isDescendantFolder(relativePath, currentDir) {
  if (currentDir === ".") return relativePath !== ".";
  return relativePath.startsWith(`${currentDir}/`);
}

export function buildRecursiveSearchScope({ currentDir = ".", folders = [], videos = [] } = {}) {
  const normalizedDir = currentDir || ".";
  return {
    folders: folders.filter((folder) => isDescendantFolder(folder.relativePath || "", normalizedDir)),
    videos: videos.filter((video) => isInCurrentTree(video.parentDir || ".", normalizedDir))
  };
}

export function filterVisibleItems({ folders = [], videos = [], query = "", sortOrder = SORT_ORDERS.LATEST }) {
  const needle = query.trim().toLowerCase();
  const filtered = needle ? {
    folders: folders.filter((folder) => folder.displayName.toLowerCase().includes(needle)),
    videos: videos.filter((video) => video.fileName.toLowerCase().includes(needle))
  } : { folders, videos };
  return {
    folders: sortFolders(filtered.folders, sortOrder),
    videos: sortVideos(filtered.videos, sortOrder)
  };
}

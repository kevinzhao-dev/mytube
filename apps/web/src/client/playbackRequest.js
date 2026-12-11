import { SORT_ORDERS } from "./videoFilters.js";

export function buildPlayRequestBody(id, { mute = true, sortOrder = SORT_ORDERS.LATEST, recursive = false } = {}) {
  return {
    id,
    mute: mute === null ? "auto" : Boolean(mute),
    latest: sortOrder === SORT_ORDERS.LATEST,
    recursive: Boolean(recursive)
  };
}

function parsePayload(event) {
  if (!event?.data) return {};
  try {
    return JSON.parse(event.data);
  } catch {
    return {};
  }
}

export function createLibraryEventSubscriber({
  EventSourceImpl = globalThis.EventSource,
  url = "/api/events",
  onConnected = () => {},
  onScanStart = () => {},
  onScanComplete = () => {},
  onScanError = () => {},
  onTranslationUpdate = () => {},
  onTranslationError = () => {},
  onTranslationRuntime = () => {},
  onTranslationIdle = () => {},
  onConnectionError = () => {}
} = {}) {
  if (!EventSourceImpl) {
    return { close() {} };
  }

  const source = new EventSourceImpl(url);
  source.addEventListener("connected", (event) => onConnected(parsePayload(event)));
  source.addEventListener("scan:start", (event) => onScanStart(parsePayload(event)));
  source.addEventListener("scan:complete", (event) => onScanComplete(parsePayload(event)));
  source.addEventListener("scan:error", (event) => onScanError(parsePayload(event)));
  source.addEventListener("translation:update", (event) => onTranslationUpdate(parsePayload(event)));
  source.addEventListener("translation:error", (event) => onTranslationError(parsePayload(event)));
  source.addEventListener("translation:runtime", (event) => onTranslationRuntime(parsePayload(event)));
  source.addEventListener("translation:idle", (event) => onTranslationIdle(parsePayload(event)));
  source.onerror = () => onConnectionError();

  return {
    close() {
      source.close();
    }
  };
}

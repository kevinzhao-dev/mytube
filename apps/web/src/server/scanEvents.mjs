export function createScanEventBroker() {
  const listeners = new Set();

  return {
    subscribe(listener) {
      listeners.add(listener);
      return () => {
        listeners.delete(listener);
      };
    },
    publish(type, payload = {}) {
      const event = { type, payload };
      for (const listener of listeners) {
        listener(event);
      }
    }
  };
}

export function formatSseEvent(type, payload = {}) {
  return `event: ${type}\ndata: ${JSON.stringify(payload)}\n\n`;
}

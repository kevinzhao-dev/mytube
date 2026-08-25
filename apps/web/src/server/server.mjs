import path from "node:path";
import { fileURLToPath } from "node:url";
import { createApp } from "./app.mjs";
import { resolveRuntimeConfig } from "./config.mjs";
import { assertLoopbackHost } from "./loopbackSecurity.mjs";

export const DEFAULT_SHUTDOWN_CLEANUP_TIMEOUT_MS = 20_000;
export const DEFAULT_HTTP_CLOSE_TIMEOUT_MS = 2_000;

function promiseWithDeadline(promise, timeoutMs, message) {
  let timer;
  const timeout = new Promise((_, reject) => {
    timer = setTimeout(() => reject(new Error(message)), timeoutMs);
  });
  return Promise.race([Promise.resolve(promise), timeout])
    .finally(() => clearTimeout(timer));
}

function closeHttpServer(server, timeoutMs) {
  return new Promise((resolve, reject) => {
    let settled = false;
    const finish = (error) => {
      if (settled) return;
      settled = true;
      clearTimeout(timer);
      if (error) reject(error);
      else resolve();
    };
    const timer = setTimeout(() => {
      if (settled) return;
      settled = true;
      try {
        server.closeAllConnections?.();
      } catch {}
      reject(new Error(`HTTP server close timed out after ${timeoutMs} ms.`));
    }, timeoutMs);
    try {
      server.close(finish);
    } catch (error) {
      finish(error);
    }
  });
}

export function installGracefulShutdown({
  processLike = process,
  server,
  closeResources,
  cleanupTimeoutMs = DEFAULT_SHUTDOWN_CLEANUP_TIMEOUT_MS,
  httpCloseTimeoutMs = DEFAULT_HTTP_CLOSE_TIMEOUT_MS,
  reportError = (error) => console.error(`video-browser backend cleanup failed: ${error.message}`)
}) {
  let shutdownPromise = null;
  const shutdown = () => {
    if (shutdownPromise) return shutdownPromise;
    shutdownPromise = (async () => {
      let cleanupFailed = false;
      try {
        await promiseWithDeadline(
          Promise.resolve().then(() => closeResources()),
          cleanupTimeoutMs,
          `Browser resource cleanup timed out after ${cleanupTimeoutMs} ms.`
        );
      } catch (error) {
        cleanupFailed = true;
        reportError(error);
      }
      try {
        await closeHttpServer(server, httpCloseTimeoutMs);
      } catch (error) {
        cleanupFailed = true;
        reportError(error);
      }
      if (cleanupFailed) processLike.exitCode = 1;
    })();
    return shutdownPromise;
  };

  processLike.once("SIGINT", shutdown);
  processLike.once("SIGTERM", shutdown);
  return shutdown;
}

export function startServer({
  runtimeConfig = resolveRuntimeConfig(),
  createAppFn = createApp,
  processLike = process,
  cleanupTimeoutMs = DEFAULT_SHUTDOWN_CLEANUP_TIMEOUT_MS,
  httpCloseTimeoutMs = DEFAULT_HTTP_CLOSE_TIMEOUT_MS,
  reportError = (message) => console.error(message),
  reportReady = (message) => console.log(message)
} = {}) {
  const { host, port, listenFd, ...appConfig } = runtimeConfig;
  assertLoopbackHost(host);
  const app = createAppFn(appConfig);
  let listenFailed = false;
  let server;

  async function handleListenFailure(error) {
    if (listenFailed) return;
    listenFailed = true;
    reportError(`video-browser backend failed at http://${host}:${port}: ${error.message}`);
    try {
      await promiseWithDeadline(
        Promise.resolve().then(() => app.locals.closeResources()),
        cleanupTimeoutMs,
        `Browser resource cleanup timed out after ${cleanupTimeoutMs} ms.`
      );
    } catch (cleanupError) {
      reportError(`video-browser backend cleanup failed: ${cleanupError.message}`);
    }
    processLike.exitCode = 1;
  }

  const onListening = (error) => {
    if (error) {
      void handleListenFailure(error);
      return;
    }
    reportReady(`video-browser backend listening at http://${host}:${port}`);
  };

  server = listenFd === null || listenFd === undefined
    ? app.listen(port, host, onListening)
    : app.listen({ fd: listenFd }, onListening);
  server.on("error", (error) => {
    void handleListenFailure(error);
  });
  installGracefulShutdown({
    processLike,
    server,
    closeResources: () => app.locals.closeResources(),
    cleanupTimeoutMs,
    httpCloseTimeoutMs,
    reportError: (error) => reportError(`video-browser backend cleanup failed: ${error.message}`)
  });
  return { app, server };
}

const isEntrypoint = process.argv[1]
  && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url);
if (isEntrypoint) startServer();

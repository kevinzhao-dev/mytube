const LOOPBACK_HOSTNAMES = new Set(["127.0.0.1", "localhost", "::1", "[::1]"]);

export function isLoopbackHostname(hostname) {
  return LOOPBACK_HOSTNAMES.has(String(hostname || "").toLowerCase());
}

export function assertLoopbackHost(hostname, label = "Browser host") {
  if (!isLoopbackHostname(hostname)) {
    throw new Error(`${label} must be a loopback hostname (127.0.0.1 or localhost).`);
  }
  return hostname;
}

function parseHttpUrl(value, { authorityOnly = false } = {}) {
  if (typeof value !== "string" || !value) return null;
  try {
    const parsed = new URL(authorityOnly ? `http://${value}` : value);
    if (
      parsed.protocol !== "http:"
      || parsed.username !== ""
      || parsed.password !== ""
      || !isLoopbackHostname(parsed.hostname)
    ) {
      return null;
    }
    if (authorityOnly && (parsed.pathname !== "/" || parsed.search || parsed.hash)) return null;
    return parsed;
  } catch {
    return null;
  }
}

export function isLoopbackAuthority(value) {
  return parseHttpUrl(value, { authorityOnly: true }) !== null;
}

export function isLoopbackOrigin(value) {
  const parsed = parseHttpUrl(value);
  return parsed !== null && parsed.origin === value;
}

export function requireLoopbackRequest(req, res, next) {
  const host = req.headers?.host;
  const origin = req.headers?.origin;
  if (!isLoopbackAuthority(host) || (origin !== undefined && !isLoopbackOrigin(origin))) {
    res.status(403).json({ error: "MyTube Browser accepts requests only from its local loopback origin." });
    return;
  }
  res.setHeader("Referrer-Policy", "no-referrer");
  res.setHeader("X-Content-Type-Options", "nosniff");
  res.setHeader("X-Frame-Options", "DENY");
  next();
}

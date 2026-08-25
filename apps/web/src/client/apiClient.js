const UNAVAILABLE_API_MESSAGE = "Server API is unavailable. Restart the video-browser server and try again.";
const INVALID_API_MESSAGE = "Server returned an invalid API response. Restart the video-browser server and try again.";

export async function readApiJson(response, fallbackMessage = "Request failed.") {
  const contentType = response.headers?.get?.("content-type") || "";
  if (!contentType.toLowerCase().includes("application/json")) {
    let text = "";
    try {
      text = await response.text();
    } catch {
      text = "";
    }
    if (response.status === 404 || /Cannot (GET|POST|PUT|PATCH|DELETE) \/api\//.test(text)) {
      throw new Error(UNAVAILABLE_API_MESSAGE);
    }
    throw new Error(fallbackMessage);
  }

  let body;
  try {
    body = await response.json();
  } catch {
    throw new Error(INVALID_API_MESSAGE);
  }

  if (!response.ok) throw new Error(body?.error || fallbackMessage);
  return body;
}

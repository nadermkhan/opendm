/**
 * Clean OpenDM Native Messaging JSON protocol message builders.
 */

export const NATIVE_HOST_NAME = "com.opendm.host";

export function buildHostPing() {
  return { action: "host_ping" };
}

export function buildLaunchApp() {
  return { action: "launch_app" };
}

export function buildExtractYouTube(url, videoId = "") {
  return {
    action: "extract_youtube",
    url: url || "",
    videoId: videoId || "",
  };
}

export function buildPromptYouTubePlaylist(playlistId, pageUrl = "", pageTitle = "") {
  const pid = String(playlistId || "").trim();
  const playlistUrl = pid ? `https://www.youtube.com/playlist?list=${encodeURIComponent(pid)}` : (pageUrl || "");
  return {
    action: "download",
    url: playlistUrl,
    page_url: pageUrl || playlistUrl,
    page_title: pageTitle || "",
    referer: "https://www.youtube.com/",
    is_user_action: true,
    prefer_single_video: false,
  };
}

export function buildInterceptDownload({
  url,
  audioUrl = "",
  filename = "",
  pageUrl = "",
  pageTitle = "",
  referer = "",
  cookies = "",
  userAgent = "",
  contentType = "",
  respHeaders = "",
  fileSize = 0,
  statusCode = 200,
  isAttachment = false,
  isUserAction = false,
  addOnly = false,
  noPrompt = false,
  preferSingleVideo = false,
  path = "",
  headers = null,
}) {
  const out = {
    action: isUserAction ? "download" : "intercept_download",
    url,
    audio_url: audioUrl || "",
    filename: filename || "",
    page_url: pageUrl || "",
    page_title: pageTitle || "",
    referer: referer || "",
    cookies: cookies || "",
    user_agent: userAgent || "",
    content_type: contentType || "",
    resp_headers: respHeaders || "",
    file_size: Number(fileSize) || 0,
    status_code: Number(statusCode) || 200,
    is_attachment: Boolean(isAttachment),
    is_user_action: Boolean(isUserAction),
    add_only: Boolean(addOnly),
    no_prompt: Boolean(noPrompt),
    prefer_single_video: Boolean(preferSingleVideo),
    path: path || "",
  };
  if (headers && typeof headers === "object" && Object.keys(headers).length > 0) {
    out.headers = headers;
  }
  return out;
}

export function buildDownloadBatch({ items = [], referer = "", userAgent = "", path = "", addOnly = false }) {
  return {
    action: "download_batch",
    items,
    referer: referer || "",
    user_agent: userAgent || "",
    path: path || "",
    add_only: Boolean(addOnly),
  };
}

export function isDownloadAccepted(resp) {
  if (!resp || typeof resp !== "object") return false;
  return ["prompting", "downloading", "started", "ok"].includes(resp.status);
}

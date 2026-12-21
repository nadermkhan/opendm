/**
 * Pure filtering, media classification, and formatting helpers for OpenDM extension & tests.
 */

export const DEFAULT_SETTINGS = Object.freeze({
  enabled: true,
  interceptDownloads: true,
  captureMedia: true,
  skipStartDialog: false,
  minFileSizeKb: 0,
  customExtensions: [],
  siteDisabledHosts: [],
  userAgent: "",
});

export const DOWNLOADABLE_EXTENSIONS = new Set([
  "zip", "rar", "7z", "tar", "gz", "bz2", "xz", "zst", "lz", "lzh", "cab", "iso", "img", "dmg", "pkg",
  "exe", "msi", "msix", "msu", "deb", "rpm", "appimage", "apk", "xapk", "ipa",
  "pdf", "epub", "mobi", "azw3", "djvu", "doc", "docx", "xls", "xlsx", "ppt", "pptx", "odt", "ods", "csv",
  "mp4", "mkv", "webm", "mov", "avi", "flv", "f4v", "wmv", "m4v", "mpg", "mpeg", "3gp", "ts", "ogv",
  "mp3", "m4a", "m4b", "aac", "flac", "wav", "ogg", "oga", "opus", "weba", "wma", "aiff", "aif", "mpa", "amr", "ape",
  "vtt", "srt", "ass", "ssa", "sub",
  "bin", "torrent", "jar", "war", "whl", "vsix", "crx", "xpi",
]);

export const WEB_ASSET_EXTENSIONS = new Set([
  "htm", "html", "xhtml", "php", "asp", "aspx", "jsp", "jspx", "cgi",
  "css", "scss", "js", "mjs", "cjs", "map", "json", "xml", "svg",
  "png", "jpg", "jpeg", "gif", "webp", "apng", "avif", "ico", "bmp",
  "woff", "woff2", "ttf", "otf", "eot",
]);

export const WEB_CONTENT_TYPES = new Set([
  "text/html",
  "application/xhtml+xml",
  "text/css",
  "text/javascript",
  "application/javascript",
  "application/x-javascript",
  "application/json",
  "text/xml",
  "application/xml",
  "text/plain",
]);

export const BINARY_DOWNLOAD_CONTENT_TYPES = new Set([
  "application/octet-stream",
  "binary/octet-stream",
  "application/force-download",
  "application/download",
  "application/x-msdownload",
  "application/x-msdos-program",
  "application/zip",
  "application/x-zip-compressed",
  "application/x-rar-compressed",
  "application/x-7z-compressed",
  "application/pdf",
  "application/x-debian-package",
  "application/x-rpm",
  "application/vnd.android.package-archive",
]);

export const MEDIA_PLAYLIST_EXTS = new Set(["m3u8", "mpd"]);
export const MEDIA_SEGMENT_EXTS = new Set(["m4s", "ts", "cmfv", "cmfa"]);
export const SUBTITLE_FILE_EXTS = new Set(["vtt", "srt", "ass", "ssa", "sub"]);

// Request-header allow-list matching MAX Video Downloader report §5.1
export const CAPTURED_HEADER_ALLOWLIST = new Set([
  "origin",
  "referer",
  "user-agent",
  "cookie",
  "accept",
  "accept-language",
  "content-type",
  "authorization",
  "proxy-authorization",
]);

export function filterCapturedHeaders(requestHeaders) {
  const out = {};
  if (!Array.isArray(requestHeaders)) return out;
  for (const h of requestHeaders) {
    if (!h?.name || !h?.value) continue;
    const lower = h.name.toLowerCase();
    if (
      CAPTURED_HEADER_ALLOWLIST.has(lower) ||
      lower.startsWith("x-") ||
      lower.startsWith("sec-fetch-") ||
      lower.startsWith("sec-ch-ua")
    ) {
      out[h.name] = String(h.value);
    }
  }
  return out;
}

// Decodes Facebook / Instagram CDN `efg` base64 query metadata (report §5.2)
export function decodeMetaEfgParam(rawUrl) {
  if (!rawUrl || typeof rawUrl !== "string") return null;
  try {
    const u = new URL(rawUrl);
    const h = u.hostname.toLowerCase();
    if (!h.includes("fbcdn.net") && !h.includes("cdninstagram.com")) return null;
    const efg = u.searchParams.get("efg");
    if (!efg) return null;
    let b64 = efg.replace(/-/g, "+").replace(/_/g, "/");
    while (b64.length % 4) b64 += "=";
    const decoded =
      typeof atob === "function"
        ? atob(b64)
        : Buffer.from(b64, "base64").toString("utf8");
    const parsed = JSON.parse(decoded);
    const tag = String(parsed?.vencode_tag || "");
    const bitrate = Number(parsed?.bitrate || 0);
    const duration = Number(parsed?.duration_s || 0);
    const isAudioOnly =
      /audio|heaac|aac|opus/i.test(tag) && !/video|avc|vp9|av1|h264|h265/i.test(tag);
    const resMatch = tag.match(/(\d{3,4})p/i) || tag.match(/\.(\d{3,4})\./);
    const quality = resMatch ? `${resMatch[1]}p` : "";
    return {
      vencodeTag: tag,
      bitrate: Number.isFinite(bitrate) ? bitrate : 0,
      duration: Number.isFinite(duration) ? duration : 0,
      quality,
      isAudioOnly,
    };
  } catch {
    return null;
  }
}

// Strips byte-range segment params from Facebook/Instagram progressive URLs so full files download
export function stripByteRangeParams(rawUrl) {
  if (!rawUrl || typeof rawUrl !== "string") return rawUrl || "";
  try {
    const u = new URL(rawUrl);
    let changed = false;
    for (const p of ["bytestart", "byteend", "bytes"]) {
      if (u.searchParams.has(p)) {
        u.searchParams.delete(p);
        changed = true;
      }
    }
    return changed ? u.href : rawUrl;
  } catch {
    return rawUrl;
  }
}

// Magic-byte sniffing for extension-less streams (report §5.3 VS())
export function sniffManifestSignature(sampleText) {
  if (!sampleText || typeof sampleText !== "string") return null;
  const trimmed = sampleText.replace(/^\uFEFF/, "").trimStart();
  if (!trimmed) return null;
  if (trimmed.startsWith("#EXTM3U")) {
    return { streamType: "hls", ext: "m3u8", isPlaylist: true, isAudio: false, isSubtitle: false };
  }
  const head = trimmed.slice(0, 512).toLowerCase();
  if (head.includes("<mpd") && (head.includes("urn:mpeg:dash:schema:mpd") || head.includes("mediapresentationduration") || head.includes("<period"))) {
    return { streamType: "dash", ext: "mpd", isPlaylist: true, isAudio: false, isSubtitle: false };
  }
  if (trimmed.startsWith("WEBVTT")) {
    return { streamType: "subtitle", ext: "vtt", isPlaylist: false, isAudio: false, isSubtitle: true };
  }
  if (/^\d+\s*\r?\n\d{2}:\d{2}:\d{2},\d{3}\s*-->\s*\d{2}:\d{2}:\d{2},\d{3}/.test(trimmed)) {
    return { streamType: "subtitle", ext: "srt", isPlaylist: false, isAudio: false, isSubtitle: true };
  }
  if (head.includes("<tt") && head.includes("ttml")) {
    return { streamType: "subtitle", ext: "ttml", isPlaylist: false, isAudio: false, isSubtitle: true };
  }
  return null;
}

// Heuristic gate for lightweight Range: bytes=0-4095 manifest sniffing on ambiguous extension-less URLs
export function shouldProbeManifestSignature({ url, statusCode = 200, method = "GET", contentType = "", contentLength = 0 }) {
  if (!isHttpUrl(url)) return false;
  if (String(method).toUpperCase() !== "GET") return false;
  if (statusCode < 200 || statusCode >= 300 || statusCode === 204) return false;
  if (url.includes("googlevideo.com")) return false;
  const ext = extractExtension(url);
  if (ext && (WEB_ASSET_EXTENSIONS.has(ext) || MEDIA_SEGMENT_EXTS.has(ext) || MEDIA_FILE_EXTS.has(ext) || MEDIA_PLAYLIST_EXTS.has(ext) || SUBTITLE_FILE_EXTS.has(ext))) {
    return false;
  }
  const ct = normalizeContentType(contentType);
  if (ct && (ct.startsWith("image/") || ct.startsWith("font/") || ct === "text/html" || ct === "text/css" || ct.includes("javascript") || ct === "application/json")) {
    return false;
  }
  if (contentLength > 2 * 1024 * 1024) return false; // Large binary blobs are not text manifests
  const pathLow = url.toLowerCase();
  const hasStreamHint =
    /\/(hls|dash|playlist|manifest|master|stream|sub|subtitle|caption|vtt|srt)([/?#_-]|$)/i.test(pathLow) ||
    ct === "text/plain" ||
    ct === "application/octet-stream" ||
    !ct;
  return Boolean(hasStreamHint && (contentLength === 0 || contentLength <= 2 * 1024 * 1024));
}
export const AUDIO_FILE_EXTS = new Set([
  "mp3", "m4a", "m4b", "aac", "opus", "ogg", "oga", "wav", "flac", "weba", "wma", "aiff", "aif", "mpa", "amr", "ape",
]);
export const MEDIA_FILE_EXTS = new Set([
  "mp4", "m4v", "mkv", "webm", "mov", "avi", "flv", "ogv", "3gp", "wmv", "mpg", "mpeg",
  ...AUDIO_FILE_EXTS,
]);

export function isHttpUrl(rawUrl) {
  if (!rawUrl || typeof rawUrl !== "string") return false;
  try {
    const u = new URL(rawUrl);
    return u.protocol === "http:" || u.protocol === "https:" || u.protocol === "ftp:";
  } catch {
    return false;
  }
}

export function getHostname(rawUrl) {
  try {
    return new URL(rawUrl).hostname.toLowerCase();
  } catch {
    return "";
  }
}

export function isYouTubePageUrl(rawUrl) {
  if (!rawUrl) return false;
  try {
    const u = new URL(rawUrl);
    const h = u.hostname.toLowerCase();
    return (
      h === "youtube.com" ||
      h.endsWith(".youtube.com") ||
      h === "youtu.be" ||
      h === "youtube-nocookie.com" ||
      h.endsWith(".youtube-nocookie.com")
    );
  } catch {
    return false;
  }
}

export function extractYouTubeVideoId(rawUrl) {
  if (!rawUrl) return "";
  try {
    const u = new URL(rawUrl);
    const h = u.hostname.toLowerCase();
    if (h === "youtu.be") {
      return u.pathname.replace(/^\/+/, "").split("/")[0] || "";
    }
    if (h.includes("youtube.com") || h.includes("youtube-nocookie.com")) {
      const v = u.searchParams.get("v");
      if (v) return v;
      const parts = u.pathname.split("/").filter(Boolean);
      if (parts.length >= 2 && ["shorts", "embed", "live", "v"].includes(parts[0])) {
        return parts[1];
      }
    }
  } catch {
    return "";
  }
  return "";
}

export function isYouTubeAlgorithmicMixId(playlistId) {
  if (!playlistId || typeof playlistId !== "string") return false;
  if (/^RDCLAK/i.test(playlistId)) return false;
  return /^RD/i.test(playlistId);
}

export function isYouTubePrivateAccountListId(playlistId) {
  if (!playlistId || typeof playlistId !== "string") return false;
  return /^(WL|LL|LM|HL)$/i.test(playlistId);
}

export function extractYouTubePlaylistId(rawUrl) {
  if (!rawUrl || !isYouTubePageUrl(rawUrl)) return "";
  try {
    const u = new URL(rawUrl);
    const list = (u.searchParams.get("list") || "").trim();
    if (/^[0-9A-Za-z_-]{2,128}$/.test(list)) {
      return list;
    }
    const browseMatch = u.pathname.match(/\/browse\/VL([0-9A-Za-z_-]{2,128})/);
    if (browseMatch && browseMatch[1]) {
      return browseMatch[1];
    }
  } catch {
    return "";
  }
  return "";
}

export function isYouTubePlaylistUrl(rawUrl) {
  const pid = extractYouTubePlaylistId(rawUrl);
  if (!pid) return false;
  return !isYouTubeAlgorithmicMixId(pid) && !isYouTubePrivateAccountListId(pid);
}

export function isYouTubePurePlaylistUrl(rawUrl) {
  return isYouTubePlaylistUrl(rawUrl) && !extractYouTubeVideoId(rawUrl);
}

export function normalizeContentType(headerVal) {
  if (!headerVal || typeof headerVal !== "string") return "";
  return headerVal.split(";")[0].trim().toLowerCase();
}

export function parseContentDisposition(headerVal) {
  if (!headerVal || typeof headerVal !== "string") {
    return { isAttachment: false, filename: "" };
  }
  const lower = headerVal.toLowerCase();
  const isAttachment = lower.includes("attachment");
  let filename = "";

  // RFC 5987 filename*=UTF-8''...
  const starMatch = headerVal.match(/filename\*\s*=\s*(?:utf-8''|UTF-8'')?([^;\r\n]+)/i);
  if (starMatch && starMatch[1]) {
    try {
      filename = decodeURIComponent(starMatch[1].trim().replace(/^["']|["']$/g, ""));
    } catch {
      filename = starMatch[1].trim().replace(/^["']|["']$/g, "");
    }
  }
  if (!filename) {
    const plainMatch = headerVal.match(/filename\s*=\s*"([^"]+)"|filename\s*=\s*([^;\r\n]+)/i);
    if (plainMatch) {
      filename = (plainMatch[1] || plainMatch[2] || "").trim();
    }
  }
  return { isAttachment, filename };
}

export function extractExtension(url = "", filename = "") {
  const fromName = (str) => {
    if (!str) return "";
    const base = str.split("/").pop().split("\\").pop().split("?")[0].split("#")[0];
    const idx = base.lastIndexOf(".");
    if (idx <= 0 || idx === base.length - 1) return "";
    return base.slice(idx + 1).toLowerCase().replace(/[^a-z0-9]/g, "");
  };
  return fromName(filename) || fromName(url);
}

export function isExpiringSignedUrl(rawUrl) {
  if (!rawUrl || typeof rawUrl !== "string") return false;
  try {
    const u = new URL(rawUrl);
    const h = u.hostname.toLowerCase();
    if (
      h === "release-assets.githubusercontent.com" ||
      h === "objects.githubusercontent.com"
    ) {
      return true;
    }
    const keys = [];
    for (const k of u.searchParams.keys()) keys.push(k.toLowerCase());
    const hasSas = keys.includes("se") && keys.includes("sig");
    const hasS3 =
      keys.includes("x-amz-signature") ||
      (keys.includes("awsaccesskeyid") && keys.includes("signature")) ||
      (keys.includes("expires") && keys.includes("signature"));
    const hasGcs = keys.includes("x-goog-signature");
    const hasCf = keys.includes("policy") && keys.includes("signature");
    return hasSas || hasS3 || hasGcs || hasCf;
  } catch {
    return false;
  }
}

export function selectPreferredDownloadUrl(initialUrl = "", finalUrl = "") {
  if (
    initialUrl &&
    finalUrl &&
    initialUrl !== finalUrl &&
    isHttpUrl(initialUrl) &&
    isExpiringSignedUrl(finalUrl)
  ) {
    return initialUrl;
  }
  return finalUrl || initialUrl || "";
}

export function isHostDisabled(rawUrl, settings) {
  const host = getHostname(rawUrl);
  if (!host) return false;
  const blocked = Array.isArray(settings?.siteDisabledHosts) ? settings.siteDisabledHosts : [];
  return blocked.some((entry) => {
    const h = String(entry || "").toLowerCase().trim();
    return h && (host === h || host.endsWith("." + h));
  });
}

export function shouldInterceptDownload({
  url,
  pageUrl = "",
  filename = "",
  contentType = "",
  isAttachment = false,
  statusCode = 200,
  method = "GET",
  fileSizeBytes = 0,
  settings = DEFAULT_SETTINGS,
}) {
  if (!settings?.enabled || !settings?.interceptDownloads) {
    return { intercept: false, reason: "extension_disabled" };
  }
  if (!isHttpUrl(url)) {
    return { intercept: false, reason: "unsupported_scheme" };
  }
  if (statusCode >= 300 && statusCode < 400) {
    return { intercept: false, reason: "redirect_status" };
  }
  if (statusCode >= 400) {
    return { intercept: false, reason: "http_error" };
  }
  if (isHostDisabled(url, settings) || (pageUrl && isHostDisabled(pageUrl, settings))) {
    return { intercept: false, reason: "site_disabled" };
  }

  const normalizedMethod = String(method || "GET").toUpperCase();
  if (normalizedMethod !== "GET" && normalizedMethod !== "HEAD" && !isAttachment) {
    return { intercept: false, reason: "non_get_without_attachment" };
  }

  const ct = normalizeContentType(contentType);
  const ext = extractExtension(url, filename);
  if (!isAttachment && ct) {
    const isSubtitleOrPlaylistText =
      ct === "text/plain" &&
      (SUBTITLE_FILE_EXTS.has(ext) || MEDIA_PLAYLIST_EXTS.has(ext));
    if (
      !isSubtitleOrPlaylistText &&
      (WEB_CONTENT_TYPES.has(ct) || ct.startsWith("image/") || ct.startsWith("font/"))
    ) {
      return { intercept: false, reason: "web_content_type" };
    }
  }

  if (!isAttachment && ext && WEB_ASSET_EXTENSIONS.has(ext)) {
    return { intercept: false, reason: "web_asset_extension" };
  }

  const minKb = Number(settings?.minFileSizeKb || 0);
  if (minKb > 0 && Number(fileSizeBytes) > 0 && Number(fileSizeBytes) < minKb * 1024) {
    return { intercept: false, reason: "below_min_size" };
  }

  if (isAttachment) {
    return { intercept: true, reason: "content_disposition_attachment" };
  }

  const customExts = new Set(
    (settings?.customExtensions || []).map((e) => String(e).toLowerCase().replace(/^\./, "").trim())
  );
  if (ext && (DOWNLOADABLE_EXTENSIONS.has(ext) || customExts.has(ext))) {
    return { intercept: true, reason: "downloadable_extension" };
  }

  if (
    ct &&
    (BINARY_DOWNLOAD_CONTENT_TYPES.has(ct) ||
      ct.startsWith("video/") ||
      ct.startsWith("audio/") ||
      ct === "application/ogg")
  ) {
    return { intercept: true, reason: "downloadable_content_type" };
  }

  return { intercept: false, reason: "not_downloadable_type" };
}

export function parseContentRangeTotal(headerVal) {
  if (!headerVal || typeof headerVal !== "string") {
    return { total: 0, isUnsizedRange: false };
  }
  const m = headerVal.match(/bytes\s+(?:\d+-\d+|\*)\/(\d+|\*)/i);
  if (!m) {
    return { total: 0, isUnsizedRange: false };
  }
  if (m[1] === "*") {
    return { total: 0, isUnsizedRange: true };
  }
  const n = Number(m[1]);
  return { total: Number.isFinite(n) && n > 0 ? n : 0, isUnsizedRange: false };
}

export function inferAudioExtension(contentType = "", url = "", filename = "") {
  const ext = extractExtension(url, filename);
  if (ext && (AUDIO_FILE_EXTS.has(ext) || MEDIA_PLAYLIST_EXTS.has(ext))) {
    return ext;
  }
  const ct = normalizeContentType(contentType);
  if (ct === "audio/mp4" || ct === "audio/x-m4a" || ct === "audio/m4a") return "m4a";
  if (ct === "audio/aac" || ct === "audio/aacp") return "aac";
  if (ct === "audio/ogg" || ct === "application/ogg") return "ogg";
  if (ct === "audio/opus") return "opus";
  if (ct === "audio/flac" || ct === "audio/x-flac") return "flac";
  if (ct === "audio/wav" || ct === "audio/x-wav" || ct === "audio/wave" || ct === "audio/vnd.wave") return "wav";
  if (ct === "audio/webm") return "weba";
  if (ct === "audio/x-ms-wma") return "wma";
  if (ct === "audio/aiff" || ct === "audio/x-aiff") return "aiff";
  if (ct === "audio/mpegurl" || ct === "audio/x-mpegurl" || ct === "application/vnd.apple.mpegurl.audio") return "m3u8";
  return "mp3";
}

export function classifyMediaResponse({
  url,
  filename = "",
  statusCode = 200,
  method = "GET",
  contentType = "",
  contentLength = 0,
  contentRange = "",
  tabUrl = "",
}) {
  if (!isHttpUrl(url)) return null;
  if (String(method).toUpperCase() !== "GET") return null;
  if (statusCode >= 300 || statusCode === 204) return null;

  // YouTube pages use native YouTubeEngine extraction via extract_youtube; ignore raw googlevideo noise chunks
  if (url.includes("googlevideo.com") || (tabUrl && isYouTubePageUrl(tabUrl))) {
    return null;
  }

  const ct = normalizeContentType(contentType);
  const ext = extractExtension(url, filename);
  if (MEDIA_SEGMENT_EXTS.has(ext)) return null;

  const isAudioPlaylistMime =
    ct === "audio/mpegurl" ||
    ct === "audio/x-mpegurl" ||
    ct === "application/vnd.apple.mpegurl.audio";

  const isPlaylist =
    MEDIA_PLAYLIST_EXTS.has(ext) ||
    isAudioPlaylistMime ||
    ct.includes("mpegurl") ||
    ct === "application/dash+xml" ||
    ct === "video/vnd.mpeg.dash.mpd";

  const isSubtitle =
    SUBTITLE_FILE_EXTS.has(ext) ||
    ct === "text/vtt" ||
    ct === "application/x-subrip" ||
    ct === "text/x-ssa" ||
    ct === "text/x-ass";

  const isAudioMime = (ct.startsWith("audio/") && !isAudioPlaylistMime) || ct === "application/ogg";
  const isAudioVideoMime = ct.startsWith("video/") || isAudioMime;
  const isMediaExt = MEDIA_FILE_EXTS.has(ext);

  if (!isPlaylist && !isSubtitle && !isAudioVideoMime && !isMediaExt) {
    return null;
  }

  const isAudio = !isSubtitle && (isAudioMime || isAudioPlaylistMime || AUDIO_FILE_EXTS.has(ext));
  const { total: rangeTotal, isUnsizedRange } = parseContentRangeTotal(contentRange);
  const effectiveSize = rangeTotal > 0 ? rangeTotal : Number(contentLength) || 0;

  // Skip tiny non-playlist/non-subtitle probes (< 64 KB for video, < 4 KB for audio) when full stream size is known
  if (!isPlaylist && !isSubtitle) {
    const sizeIsFullStream = rangeTotal > 0 || (statusCode !== 206 && !isUnsizedRange);
    if (sizeIsFullStream && effectiveSize > 0) {
      const minBytes = isAudio ? 4096 : 65536;
      if (effectiveSize < minBytes) {
        return null;
      }
    }
  }

  const isDash =
    ext === "mpd" ||
    ct === "application/dash+xml" ||
    ct === "video/vnd.mpeg.dash.mpd";

  const isHls =
    ext === "m3u8" ||
    isAudioPlaylistMime ||
    ct.includes("mpegurl");

  const resolvedExt =
    ext ||
    (isSubtitle
      ? ct === "application/x-subrip"
        ? "srt"
        : ct === "text/x-ssa"
          ? "ssa"
          : ct === "text/x-ass"
            ? "ass"
            : "vtt"
      : isPlaylist
        ? isDash
          ? "mpd"
          : "m3u8"
        : isAudio
          ? inferAudioExtension(ct, url, filename)
          : ct === "video/webm"
            ? "webm"
            : "mp4");

  const streamType = isSubtitle
    ? "subtitle"
    : isDash
      ? "dash"
      : isHls
        ? "hls"
        : "direct";

  const metaEfg = decodeMetaEfgParam(url);
  const cleanUrl = metaEfg ? stripByteRangeParams(url) : url;

  return {
    url: cleanUrl,
    ext: resolvedExt,
    contentType: ct,
    size: effectiveSize,
    isPlaylist,
    isDash,
    isAudio: metaEfg ? Boolean(metaEfg.isAudioOnly) : isAudio,
    isSubtitle,
    streamType,
    quality: metaEfg?.quality || "",
    duration: metaEfg?.duration || 0,
  };
}

export function formatBytes(bytes) {
  const n = Number(bytes);
  if (!Number.isFinite(n) || n <= 0) return "";
  const units = ["B", "KB", "MB", "GB", "TB"];
  let idx = 0;
  let val = n;
  while (val >= 1024 && idx < units.length - 1) {
    val /= 1024;
    idx += 1;
  }
  return `${val >= 100 || idx === 0 ? Math.round(val) : val.toFixed(1)} ${units[idx]}`;
}

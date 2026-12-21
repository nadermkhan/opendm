/**
 * Passive webRequest metadata & media sniffer.
 * Joins request headers by requestId (report §5.1–§5.2) and performs a bounded
 * 4 KiB Range sniff fallback (report §5.3 VS()) for ambiguous extension-less streams.
 */

import { ext, tabsSendMessage } from "../shared/ext_api.js";
import {
  classifyMediaResponse,
  filterCapturedHeaders,
  isYouTubePageUrl,
  parseContentDisposition,
  parseContentRangeTotal,
  shouldProbeManifestSignature,
  sniffManifestSignature,
} from "../shared/filter_rules.js";
import {
  clearTabMedia,
  deleteRequestHeadersById,
  ensureHydrated,
  getHeaderMeta,
  getRequestHeadersById,
  getSettingsSync,
  getTabMedia,
  recordHeaderMeta,
  recordRequestHeadersById,
  recordTabMedia,
  updateBadge,
} from "./state.js";

const probedUrls = new Set();

function findHeader(headers, nameLower) {
  if (!Array.isArray(headers)) return "";
  for (const h of headers) {
    if (h?.name && h.name.toLowerCase() === nameLower) {
      return h.value || "";
    }
  }
  return "";
}

export function headersArrayToRaw(headers) {
  if (!Array.isArray(headers) || headers.length === 0) return "";
  return headers.map((h) => `${h.name}: ${h.value || ""}`).join("\r\n");
}

function getSafeProbeHeaders(capturedHeaders) {
  const out = {};
  if (!capturedHeaders || typeof capturedHeaders !== "object") return out;
  for (const [k, v] of Object.entries(capturedHeaders)) {
    const lk = k.toLowerCase();
    // Skip forbidden fetch headers in extension service workers
    if (lk === "origin" || lk === "referer" || lk === "user-agent" || lk === "cookie" || lk.startsWith("sec-")) {
      continue;
    }
    out[k] = v;
  }
  return out;
}

async function probeManifestSignature(url, capturedHeaders) {
  if (probedUrls.has(url) || typeof fetch !== "function") return null;
  if (probedUrls.size > 400) probedUrls.clear();
  probedUrls.add(url);

  const controller = typeof AbortController === "function" ? new AbortController() : null;
  const timer = controller ? setTimeout(() => controller.abort(), 5000) : null;
  try {
    const headers = { ...getSafeProbeHeaders(capturedHeaders), Range: "bytes=0-4095" };
    const resp = await fetch(url, {
      method: "GET",
      credentials: "omit",
      headers,
      signal: controller ? controller.signal : undefined,
    });
    if (!resp.ok && resp.status !== 206) return null;
    const buf = await resp.arrayBuffer();
    const slice = new Uint8Array(buf, 0, Math.min(buf.byteLength, 1024));
    const decoder = new TextDecoder("utf-8", { fatal: false });
    const sample = decoder.decode(slice);
    return sniffManifestSignature(sample);
  } catch {
    return null;
  } finally {
    if (timer) clearTimeout(timer);
  }
}

export function initMediaSniffer() {
  if (!ext?.webRequest) return;

  ext.webRequest.onBeforeRequest?.addListener(
    (details) => {
      if (!details?.url) return;
      if (
        details.type === "main_frame" &&
        (details.frameId === 0 || details.frameId == null) &&
        details.tabId != null &&
        details.tabId >= 0
      ) {
        void clearTabMedia(details.tabId);
      }
      recordHeaderMeta(details.url, {
        method: details.method || "GET",
        tabId: details.tabId,
        type: details.type,
      });
    },
    { urls: ["http://*/*", "https://*/*"] }
  );

  ext.webRequest.onSendHeaders?.addListener(
    (details) => {
      if (!details?.url) return;
      const filtered = filterCapturedHeaders(details.requestHeaders);
      if (details.requestId && Object.keys(filtered).length > 0) {
        recordRequestHeadersById(details.requestId, filtered);
      }
      const referer = findHeader(details.requestHeaders, "referer");
      const userAgent = findHeader(details.requestHeaders, "user-agent");
      if (referer || userAgent || Object.keys(filtered).length > 0) {
        recordHeaderMeta(details.url, {
          referer,
          userAgent,
          ...(Object.keys(filtered).length > 0 ? { headers: filtered } : {}),
        });
      }
    },
    { urls: ["http://*/*", "https://*/*"] },
    ["requestHeaders"]
  );

  ext.webRequest.onCompleted?.addListener(
    (details) => {
      if (details?.requestId) deleteRequestHeadersById(details.requestId);
    },
    { urls: ["http://*/*", "https://*/*"] }
  );

  ext.webRequest.onErrorOccurred?.addListener(
    (details) => {
      if (details?.requestId) deleteRequestHeadersById(details.requestId);
    },
    { urls: ["http://*/*", "https://*/*"] }
  );

  ext.webRequest.onHeadersReceived?.addListener(
    async (details) => {
      if (!details?.url) return;

      const reqHeaders = (details.requestId ? getRequestHeadersById(details.requestId) : null) || {};
      const contentType = findHeader(details.responseHeaders, "content-type");
      const contentDisposition = findHeader(details.responseHeaders, "content-disposition");
      const contentRange = findHeader(details.responseHeaders, "content-range");
      const contentLength = Number(findHeader(details.responseHeaders, "content-length") || 0);
      const { total: rangeTotal } = parseContentRangeTotal(contentRange);
      const effectiveLength = rangeTotal > 0 ? rangeTotal : contentLength;
      const { isAttachment, filename } = parseContentDisposition(contentDisposition);
      const prior = getHeaderMeta(details.url);
      const mergedHeaders = { ...(prior?.headers || {}), ...reqHeaders };

      // Record synchronously before any await so Chromium downloads.onCreated never races
      recordHeaderMeta(details.url, {
        statusCode: details.statusCode || 200,
        contentType,
        contentDisposition,
        contentRange,
        isAttachment,
        filename: filename || prior?.filename || "",
        contentLength: effectiveLength,
        respHeaders: headersArrayToRaw(details.responseHeaders),
        ...(Object.keys(mergedHeaders).length > 0 ? { headers: mergedHeaders } : {}),
      });

      await ensureHydrated();

      const settings = getSettingsSync();
      if (!settings.enabled || !settings.captureMedia || details.tabId == null || details.tabId < 0) {
        return;
      }

      let tabUrl = "";
      let pageTitle = "";
      try {
        const tab = await ext.tabs.get(details.tabId);
        tabUrl = tab?.url || "";
        pageTitle = tab?.title || "";
      } catch {
        // Tab closed or unavailable
      }

      // Skip YouTube raw streams (handled natively by YouTubeEngine)
      if (details.url.includes("googlevideo.com") || (tabUrl && isYouTubePageUrl(tabUrl))) {
        return;
      }

      let media = classifyMediaResponse({
        url: details.url,
        filename: filename || prior?.filename || "",
        statusCode: details.statusCode,
        method: prior?.method || details.method || "GET",
        contentType,
        contentLength,
        contentRange,
        tabUrl,
      });

      // Fallback Range sniff for ambiguous extension-less HLS / DASH / WebVTT streams
      if (
        !media &&
        shouldProbeManifestSignature({
          url: details.url,
          statusCode: details.statusCode,
          method: prior?.method || details.method || "GET",
          contentType,
          contentLength: effectiveLength,
        })
      ) {
        const sniffed = await probeManifestSignature(details.url, mergedHeaders);
        if (sniffed) {
          media = {
            url: details.url,
            ext: sniffed.ext,
            contentType:
              sniffed.streamType === "hls"
                ? "application/vnd.apple.mpegurl"
                : sniffed.streamType === "dash"
                  ? "application/dash+xml"
                  : "text/vtt",
            size: effectiveLength,
            isPlaylist: sniffed.isPlaylist,
            isDash: sniffed.streamType === "dash",
            isAudio: false,
            isSubtitle: sniffed.isSubtitle,
            streamType: sniffed.streamType,
            quality: "",
            duration: 0,
          };
        }
      }

      if (!media) return;

      const defaultTitleName = pageTitle ? `${pageTitle}.${media.ext}` : "";
      media.filename = filename || defaultTitleName;
      media.pageTitle = pageTitle;
      media.pageUrl = tabUrl;
      media.referer = prior?.referer || reqHeaders.Referer || reqHeaders.referer || tabUrl;
      if (Object.keys(mergedHeaders).length > 0) {
        media.headers = mergedHeaders;
      }

      const shouldNotify = await recordTabMedia(details.tabId, media);
      if (shouldNotify) {
        const items = await getTabMedia(details.tabId);
        await tabsSendMessage(details.tabId, {
          type: "OPENDM_MEDIA_UPDATE",
          media: items,
        });
      }
    },
    { urls: ["http://*/*", "https://*/*"] },
    ["responseHeaders"]
  );

  ext.tabs?.onRemoved?.addListener((tabId) => {
    void clearTabMedia(tabId);
  });

  ext.tabs?.onUpdated?.addListener((tabId, changeInfo, tab) => {
    if (changeInfo.status === "complete" && tab?.url) {
      void (async () => {
        await updateBadge(tabId, tab.url);
        const items = await getTabMedia(tabId);
        if (items.length > 0) {
          await tabsSendMessage(tabId, {
            type: "OPENDM_MEDIA_UPDATE",
            media: items,
          });
        }
      })();
    }
  });
}

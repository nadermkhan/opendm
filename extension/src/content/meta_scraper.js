/**
 * OpenDM Meta (Facebook / Instagram / Threads) embedded JSON & HTML video scraper.
 * Inspired by MAX Video Downloader report §5.6.1.
 * Runs in ISOLATED world using safe DOM/JSON APIs only and zero privileged permissions.
 */
(() => {
  if (globalThis.__opendmMetaScraperInitialized) return;
  globalThis.__opendmMetaScraperInitialized = true;

  const doc = globalThis.document;
  const win = globalThis.window || globalThis;
  if (!doc) return;

  const extApi =
    typeof globalThis.browser !== "undefined" && globalThis.browser.runtime
      ? globalThis.browser
      : globalThis.chrome;

  const VIDEO_KEY_MAP = new Map([
    ["browser_native_hd_url", { quality: "HD", rank: 90 }],
    ["playable_url_quality_hd", { quality: "HD", rank: 90 }],
    ["hd_src_no_ratelimit", { quality: "HD", rank: 95 }],
    ["hd_src", { quality: "HD", rank: 88 }],
    ["browser_native_sd_url", { quality: "SD", rank: 50 }],
    ["playable_url", { quality: "SD", rank: 50 }],
    ["sd_src_no_ratelimit", { quality: "SD", rank: 55 }],
    ["sd_src", { quality: "SD", rank: 48 }],
    ["progressive_url", { quality: "MP4", rank: 60 }],
    ["hls_playlist_url", { quality: "HLS", rank: 80, isHls: true }],
  ]);

  const reportedUrls = new Set();
  let lastScannedHref = "";
  let scanTimer = null;

  function sanitizeTitle(raw, fallback = "meta_video") {
    return (
      String(raw || doc.title || fallback)
        .replace(/[<>:"/\\|?*]+/g, "_")
        .replace(/\s+/g, " ")
        .trim()
        .slice(0, 120) || fallback
    );
  }

  function decodeJsonEscapedUrl(raw) {
    if (!raw || typeof raw !== "string") return "";
    return raw
      .replace(/\\u0025/gi, "%")
      .replace(/\\u0026/gi, "&")
      .replace(/\\u003d/gi, "=")
      .replace(/\\u002f/gi, "/")
      .replace(/\\\//g, "/");
  }

  function stripByteRange(rawUrl) {
    try {
      const u = new URL(rawUrl);
      for (const p of ["bytestart", "byteend", "bytes"]) {
        u.searchParams.delete(p);
      }
      return u.href;
    } catch {
      return rawUrl;
    }
  }

  function isMetaMediaUrl(rawUrl) {
    if (!rawUrl || typeof rawUrl !== "string") return false;
    try {
      const u = new URL(rawUrl);
      if (u.protocol !== "http:" && u.protocol !== "https:") return false;
      const h = u.hostname.toLowerCase();
      return (
        h.includes("fbcdn.net") ||
        h.includes("cdninstagram.com") ||
        h.includes("fbsbx.com") ||
        /\.m3u8(\?|$)/i.test(u.pathname + u.search) ||
        /\.mp4(\?|$)/i.test(u.pathname + u.search)
      );
    } catch {
      return false;
    }
  }

  function walkJsonForMedia(node, outMap, depth = 0) {
    if (!node || depth > 14 || typeof node !== "object") return;
    if (Array.isArray(node)) {
      for (let i = 0; i < node.length; i++) {
        walkJsonForMedia(node[i], outMap, depth + 1);
      }
      return;
    }

    for (const [key, val] of Object.entries(node)) {
      if (typeof val === "string") {
        const meta = VIDEO_KEY_MAP.get(key);
        if (meta) {
          const decoded = stripByteRange(decodeJsonEscapedUrl(val));
          if (isMetaMediaUrl(decoded) && !outMap.has(decoded)) {
            const isHls = Boolean(meta.isHls || /\.m3u8(\?|$)/i.test(decoded));
            outMap.set(decoded, {
              url: decoded,
              ext: isHls ? "m3u8" : "mp4",
              streamType: isHls ? "hls" : "direct",
              contentType: isHls ? "application/vnd.apple.mpegurl" : "video/mp4",
              isPlaylist: isHls,
              isAudio: false,
              isSubtitle: false,
              quality: meta.quality,
              rank: meta.rank,
            });
          }
        }
      } else if (key === "video_versions" && Array.isArray(val)) {
        for (const ver of val) {
          if (ver && typeof ver.url === "string") {
            const decoded = stripByteRange(decodeJsonEscapedUrl(ver.url));
            if (isMetaMediaUrl(decoded) && !outMap.has(decoded)) {
              const h = Number(ver.height) || 0;
              outMap.set(decoded, {
                url: decoded,
                ext: "mp4",
                streamType: "direct",
                contentType: "video/mp4",
                isPlaylist: false,
                isAudio: false,
                isSubtitle: false,
                quality: h > 0 ? `${h}p` : "MP4",
                rank: h > 0 ? h : 60,
              });
            }
          }
        }
      } else if (key === "progressive_urls" && Array.isArray(val)) {
        for (const p of val) {
          if (p && typeof p.progressive_url === "string") {
            const decoded = stripByteRange(decodeJsonEscapedUrl(p.progressive_url));
            if (isMetaMediaUrl(decoded) && !outMap.has(decoded)) {
              const q = String(p?.metadata?.quality || "MP4");
              outMap.set(decoded, {
                url: decoded,
                ext: "mp4",
                streamType: "direct",
                contentType: "video/mp4",
                isPlaylist: false,
                isAudio: false,
                isSubtitle: false,
                quality: q,
                rank: /hd/i.test(q) ? 85 : 55,
              });
            }
          }
        }
      } else if (val && typeof val === "object") {
        walkJsonForMedia(val, outMap, depth + 1);
      }
    }
  }

  function extractFromHtmlText(htmlText) {
    const outMap = new Map();
    if (!htmlText || typeof htmlText !== "string") return [];

    // 1. Parse JSON blobs inside <script type="application/json"> tags
    const scriptRx = /<script\b[^>]*type=["']application\/json["'][^>]*>([\s\S]*?)<\/script>/gi;
    let m;
    while ((m = scriptRx.exec(htmlText)) !== null) {
      const body = m[1]?.trim();
      if (!body || body.length < 20) continue;
      if (!/playable_url|browser_native_|video_versions|hd_src|hls_playlist_url|progressive_url/i.test(body)) {
        continue;
      }
      try {
        const parsed = JSON.parse(body);
        walkJsonForMedia(parsed, outMap);
      } catch {
        // Fall through to regex extractor below
      }
    }

    // 2. Fallback targeted key extraction for non-strict JSON blobs
    const keyRx = /"(browser_native_hd_url|browser_native_sd_url|playable_url_quality_hd|playable_url|hd_src_no_ratelimit|hd_src|sd_src_no_ratelimit|sd_src|hls_playlist_url)"\s*:\s*"(https?:\\?\/\\?\/[^"]+)"/gi;
    while ((m = keyRx.exec(htmlText)) !== null) {
      const meta = VIDEO_KEY_MAP.get(m[1].toLowerCase()) || { quality: "MP4", rank: 50 };
      const decoded = stripByteRange(decodeJsonEscapedUrl(m[2]));
      if (isMetaMediaUrl(decoded) && !outMap.has(decoded)) {
        const isHls = Boolean(meta.isHls || /\.m3u8(\?|$)/i.test(decoded));
        outMap.set(decoded, {
          url: decoded,
          ext: isHls ? "m3u8" : "mp4",
          streamType: isHls ? "hls" : "direct",
          contentType: isHls ? "application/vnd.apple.mpegurl" : "video/mp4",
          isPlaylist: isHls,
          isAudio: false,
          isSubtitle: false,
          quality: meta.quality,
          rank: meta.rank,
        });
      }
    }

    const title = sanitizeTitle(doc.title, "video");
    return Array.from(outMap.values())
      .sort((a, b) => (b.rank || 0) - (a.rank || 0))
      .slice(0, 12)
      .map((item) => ({
        ...item,
        filename: `${title}${item.quality ? "_" + item.quality : ""}.${item.ext}`,
        label: `${title} (${item.quality || item.ext.toUpperCase()})`,
        referer: win.location?.href || "",
      }));
  }

  function reportItems(items) {
    if (!extApi?.runtime?.sendMessage || !Array.isArray(items) || items.length === 0) return;
    const fresh = items.filter((item) => {
      if (!item?.url || reportedUrls.has(item.url)) return false;
      reportedUrls.add(item.url);
      return true;
    });
    if (fresh.length === 0) return;
    try {
      const ret = extApi.runtime.sendMessage({
        type: "OPENDM_REPORT_DOM_MEDIA",
        items: fresh,
      });
      if (ret && typeof ret.catch === "function") ret.catch(() => {});
    } catch {
      // Ignore disconnected context
    }
  }

  function scanDocumentScripts() {
    const outMap = new Map();
    const scripts = doc.querySelectorAll ? doc.querySelectorAll('script[type="application/json"]') : [];
    for (const s of scripts) {
      const txt = s?.textContent || "";
      if (!txt || txt.length < 20) continue;
      if (!/playable_url|browser_native_|video_versions|hd_src|hls_playlist_url|progressive_url/i.test(txt)) {
        continue;
      }
      try {
        walkJsonForMedia(JSON.parse(txt), outMap);
      } catch {
        // Ignore unparseable script tags
      }
    }
    const title = sanitizeTitle(doc.title, "video");
    const items = Array.from(outMap.values())
      .sort((a, b) => (b.rank || 0) - (a.rank || 0))
      .slice(0, 12)
      .map((item) => ({
        ...item,
        filename: `${title}${item.quality ? "_" + item.quality : ""}.${item.ext}`,
        label: `${title} (${item.quality || item.ext.toUpperCase()})`,
        referer: win.location?.href || "",
      }));
    reportItems(items);
  }

  async function fetchCurrentPageMedia() {
    const href = win.location?.href || "";
    if (!href || typeof fetch !== "function") return;
    // Fetch same-origin HTML on post/reel/video/watch pages where SPA scripts may omit JSON
    if (!/\/(reel|reels|videos|watch|p|post|share|stories)\b/i.test(href)) return;
    try {
      const resp = await fetch(href, {
        credentials: "same-origin",
        headers: { Accept: "text/html" },
      });
      if (!resp.ok) return;
      const html = await resp.text();
      reportItems(extractFromHtmlText(html));
    } catch {
      // Ignore network/CORS errors
    }
  }

  function scheduleScan() {
    if (scanTimer) return;
    scanTimer = setTimeout(() => {
      scanTimer = null;
      const href = win.location?.href || "";
      scanDocumentScripts();
      if (href && href !== lastScannedHref) {
        lastScannedHref = href;
        void fetchCurrentPageMedia();
      }
    }, 600);
    scanTimer?.unref?.();
  }

  // Export pure extractor for unit tests
  if (typeof module !== "undefined" && module.exports) {
    module.exports = { extractFromHtmlText };
  }

  scheduleScan();
  doc.addEventListener("play", scheduleScan, true);
  win.addEventListener?.("popstate", scheduleScan);
  const poll = setInterval(() => {
    const href = win.location?.href || "";
    if (href && href !== lastScannedHref) {
      scheduleScan();
    }
  }, 1500);
  poll?.unref?.();
})();

/**
 * OpenDM Site-Specific Embedded JSON Extractors (TikTok, Douyin, Vimeo, iQIYI).
 * Inspired by MAX Video Downloader report §5.6.2 & §5.6.4.
 * Runs in ISOLATED world using safe DOM/JSON APIs only and zero privileged permissions.
 */
(() => {
  if (globalThis.__opendmSiteExtractorsInitialized) return;
  globalThis.__opendmSiteExtractorsInitialized = true;

  const doc = globalThis.document;
  const win = globalThis.window || globalThis;
  if (!doc) return;

  const extApi =
    typeof globalThis.browser !== "undefined" && globalThis.browser.runtime
      ? globalThis.browser
      : globalThis.chrome;

  const reportedUrls = new Set();
  let lastHref = "";

  function sanitizeTitle(raw, fallback = "video") {
    return (
      String(raw || doc.title || fallback)
        .replace(/[<>:"/\\|?*]+/g, "_")
        .replace(/\s+/g, " ")
        .trim()
        .slice(0, 120) || fallback
    );
  }

  function isValidHttpUrl(raw) {
    if (!raw || typeof raw !== "string") return false;
    try {
      const u = new URL(raw);
      return u.protocol === "http:" || u.protocol === "https:";
    } catch {
      return false;
    }
  }

  function extractTikTokItems(rehydrationJson) {
    const items = [];
    const seen = new Set();
    if (!rehydrationJson || typeof rehydrationJson !== "object") return items;

    const scope = rehydrationJson.__DEFAULT_SCOPE__ || {};
    const detail = scope["webapp.video-detail"]?.itemInfo?.itemStruct;
    if (!detail?.video) return items;

    const title = sanitizeTitle(detail.desc || doc.title, "tiktok_video");
    const pushUrl = (rawUrl, quality, ext = "mp4") => {
      if (!isValidHttpUrl(rawUrl) || seen.has(rawUrl)) return;
      seen.add(rawUrl);
      items.push({
        url: rawUrl,
        ext,
        streamType: "direct",
        contentType: "video/mp4",
        isPlaylist: false,
        isAudio: false,
        isSubtitle: false,
        quality: quality || "",
        filename: `${title}${quality ? "_" + quality : ""}.${ext}`,
        label: `${title}${quality ? " (" + quality + ")" : ""}`,
        referer: "https://www.tiktok.com/",
      });
    };

    const bitrates = Array.isArray(detail.video.bitrateInfo) ? detail.video.bitrateInfo : [];
    for (const br of bitrates) {
      const urlList = br?.PlayAddr?.UrlList || [];
      const h = Number(br?.PlayAddr?.Height) || 0;
      const q = h > 0 ? `${h}p` : br?.GearName || "";
      if (urlList[0]) pushUrl(urlList[0], q, "mp4");
    }
    if (detail.video.playAddr) pushUrl(detail.video.playAddr, "Play", "mp4");
    if (detail.video.downloadAddr) pushUrl(detail.video.downloadAddr, "Download", "mp4");
    return items;
  }

  function extractDouyinItems(renderDataJson) {
    const items = [];
    const seen = new Set();
    const walk = (node, depth = 0) => {
      if (!node || typeof node !== "object" || depth > 10) return;
      if (Array.isArray(node.bitRateList)) {
        const title = sanitizeTitle(node.desc || doc.title, "douyin_video");
        for (const br of node.bitRateList) {
          const urls = br?.playAddr || br?.play_addr?.url_list || [];
          const first = Array.isArray(urls) ? (typeof urls[0] === "string" ? urls[0] : urls[0]?.src) : "";
          const h = Number(br?.height) || 0;
          const q = h > 0 ? `${h}p` : br?.gearName || "";
          if (first && isValidHttpUrl(first) && !seen.has(first)) {
            seen.add(first);
            items.push({
              url: first,
              ext: "mp4",
              streamType: "direct",
              contentType: "video/mp4",
              isPlaylist: false,
              isAudio: false,
              isSubtitle: false,
              quality: q,
              filename: `${title}${q ? "_" + q : ""}.mp4`,
              label: `${title}${q ? " (" + q + ")" : ""}`,
              referer: "https://www.douyin.com/",
            });
          }
        }
      }
      for (const v of Object.values(node)) {
        if (v && typeof v === "object") walk(v, depth + 1);
      }
    };
    walk(renderDataJson);
    return items.slice(0, 10);
  }

  async function extractVimeoItems() {
    const href = win.location?.href || "";
    const idMatch = href.match(/vimeo\.com\/(?:video\/)?(\d{5,})/);
    if (!idMatch) return [];
    const configUrl = `https://player.vimeo.com/video/${idMatch[1]}/config`;
    try {
      const resp = await fetch(configUrl, { credentials: "include" });
      if (!resp.ok) return [];
      const cfg = await resp.json();
      const title = sanitizeTitle(cfg?.video?.title || doc.title, `vimeo_${idMatch[1]}`);
      const items = [];
      const files = cfg?.request?.files || {};

      // Progressive MP4 streams
      if (Array.isArray(files.progressive)) {
        const sorted = [...files.progressive].sort((a, b) => (Number(b.height) || 0) - (Number(a.height) || 0));
        for (const p of sorted) {
          if (!isValidHttpUrl(p?.url)) continue;
          const q = p.quality || (p.height ? `${p.height}p` : "MP4");
          items.push({
            url: p.url,
            ext: "mp4",
            streamType: "direct",
            contentType: "video/mp4",
            isPlaylist: false,
            isAudio: false,
            isSubtitle: false,
            quality: q,
            filename: `${title}_${q}.mp4`,
            label: `${title} (${q})`,
            referer: "https://player.vimeo.com/",
          });
        }
      }

      // HLS master playlist
      const hlsDef = files?.hls?.default_cdn;
      const hlsUrl = hlsDef ? files.hls.cdns?.[hlsDef]?.url : "";
      if (isValidHttpUrl(hlsUrl)) {
        items.push({
          url: hlsUrl,
          ext: "m3u8",
          streamType: "hls",
          contentType: "application/vnd.apple.mpegurl",
          isPlaylist: true,
          isAudio: false,
          isSubtitle: false,
          quality: "HLS",
          filename: `${title}.m3u8`,
          label: `${title} (HLS Master)`,
          referer: "https://player.vimeo.com/",
        });
      }

      // Text tracks (subtitles)
      const textTracks = cfg?.request?.text_tracks || [];
      for (const tt of textTracks) {
        if (!isValidHttpUrl(tt?.url)) continue;
        const lang = tt.lang || "";
        items.push({
          url: tt.url,
          ext: "vtt",
          streamType: "subtitle",
          contentType: "text/vtt",
          isPlaylist: false,
          isAudio: false,
          isSubtitle: true,
          quality: lang.toUpperCase(),
          filename: `${title}${lang ? "." + lang : ""}.vtt`,
          label: `Subtitle: ${tt.label || lang || "VTT"}`,
          referer: "https://player.vimeo.com/",
        });
      }
      return items;
    } catch {
      return [];
    }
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

  function scanPage() {
    const host = (win.location?.hostname || "").toLowerCase();
    const href = win.location?.href || "";
    if (href === lastHref) return;
    lastHref = href;

    if (host.includes("tiktok.com")) {
      const el = doc.getElementById?.("__UNIVERSAL_DATA_FOR_REHYDRATION__");
      if (el?.textContent) {
        try {
          reportItems(extractTikTokItems(JSON.parse(el.textContent)));
        } catch {
          // Ignore malformed JSON
        }
      }
    } else if (host.includes("douyin.com")) {
      const el = doc.getElementById?.("RENDER_DATA");
      if (el?.textContent) {
        try {
          reportItems(extractDouyinItems(JSON.parse(decodeURIComponent(el.textContent))));
        } catch {
          // Ignore malformed JSON
        }
      }
    } else if (host.includes("vimeo.com")) {
      void extractVimeoItems().then(reportItems);
    }
  }

  if (typeof module !== "undefined" && module.exports) {
    module.exports = { extractTikTokItems, extractDouyinItems };
  }

  setTimeout(scanPage, 400);
  win.addEventListener?.("popstate", scanPage);
  const poll = setInterval(scanPage, 1800);
  poll?.unref?.();
})();

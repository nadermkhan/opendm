/**
 * OpenDM Universal Media Hover & Audio Panel (Shadow DOM UI).
 * Pure DOM element construction only; safe for strict AMO/CWS review.
 */
(() => {
  if (globalThis.__opendmMediaPanelInitialized) return;
  globalThis.__opendmMediaPanelInitialized = true;

  const doc = globalThis.document;
  const win = globalThis.window || globalThis;
  if (!doc) return;

  const isTopFrame = (() => {
    try {
      return !win.top || win.self === win.top || win === win.top;
    } catch {
      return false;
    }
  })();

  const extApi =
    typeof globalThis.browser !== "undefined" && globalThis.browser.runtime
      ? globalThis.browser
      : globalThis.chrome;

  const AUDIO_EXT_SET = new Set([
    "mp3", "m4a", "m4b", "aac", "opus", "ogg", "oga", "wav", "flac", "weba", "wma", "aiff", "aif", "mpa", "amr", "ape",
  ]);
  const VIDEO_EXT_SET = new Set([
    "mp4", "m4v", "mkv", "webm", "mov", "avi", "flv", "ogv", "3gp", "wmv", "mpg", "mpeg", "m3u8", "mpd",
  ]);
  const SUBTITLE_EXT_SET = new Set(["vtt", "srt", "ass", "ssa", "sub"]);
  const SEGMENT_EXT_SET = new Set(["m4s", "ts", "cmfv", "cmfa"]);

  function sendMessageAsync(payload) {
    if (!extApi?.runtime?.sendMessage) return Promise.resolve(null);
    return new Promise((resolve) => {
      let settled = false;
      const done = (res) => {
        if (!settled) {
          settled = true;
          resolve(res ?? null);
        }
      };
      try {
        const ret = extApi.runtime.sendMessage(payload, done);
        if (ret && typeof ret.then === "function") {
          ret.then(done).catch(() => done(null));
        }
      } catch {
        done(null);
      }
    });
  }

  function formatBytes(bytes) {
    const n = Number(bytes);
    if (!Number.isFinite(n) || n <= 0) return "";
    const units = ["B", "KB", "MB", "GB"];
    let idx = 0;
    let val = n;
    while (val >= 1024 && idx < units.length - 1) {
      val /= 1024;
      idx += 1;
    }
    return `${val >= 100 || idx === 0 ? Math.round(val) : val.toFixed(1)} ${units[idx]}`;
  }

  function isYouTubeHost() {
    const h = (win.location?.hostname || "").toLowerCase();
    return (
      h === "youtube.com" ||
      h.endsWith(".youtube.com") ||
      h === "youtu.be" ||
      h === "youtube-nocookie.com" ||
      h.endsWith(".youtube-nocookie.com")
    );
  }

  function isYouTubeMusicHost() {
    const h = (win.location?.hostname || "").toLowerCase();
    return h === "music.youtube.com";
  }

  function extractYouTubeVideoIdFromUrl(rawUrl) {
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

  function extractYouTubePlaylistIdFromUrl(rawUrl) {
    if (!rawUrl || !isYouTubeHost()) return "";
    try {
      const u = new URL(rawUrl);
      let pid = (u.searchParams.get("list") || "").trim();
      if (!pid) {
        const m = u.pathname.match(/\/browse\/VL([0-9A-Za-z_-]{2,128})/);
        if (m && m[1]) pid = m[1];
      }
      if (!/^[0-9A-Za-z_-]{2,128}$/.test(pid)) return "";
      if (/^RD(?!CLAK)/i.test(pid) || /^(WL|LL|LM|HL)$/i.test(pid)) return "";
      return pid;
    } catch {
      return "";
    }
  }

  function sanitizeTitle(raw, fallback = "media") {
    return (
      String(raw || doc.title || fallback)
        .replace(/\s*-\s*YouTube(\s+Music)?$/i, "")
        .replace(/[<>:"/\\|?*]+/g, "_")
        .trim() || fallback
    );
  }

  function resolveHttpUrl(rawSrc) {
    if (!rawSrc || typeof rawSrc !== "string") return "";
    const trimmed = rawSrc.trim();
    if (!trimmed || trimmed.startsWith("blob:") || trimmed.startsWith("data:")) return "";
    try {
      const u = new URL(trimmed, win.location?.href || undefined);
      if (u.protocol === "http:" || u.protocol === "https:") {
        return u.href;
      }
    } catch {
      if (/^https?:\/\//i.test(trimmed)) return trimmed;
    }
    return "";
  }

  function extractUrlExtension(rawUrl) {
    if (!rawUrl || typeof rawUrl !== "string") return "";
    const base = rawUrl.split("/").pop().split("\\").pop().split("?")[0].split("#")[0];
    const idx = base.lastIndexOf(".");
    if (idx <= 0 || idx === base.length - 1) return "";
    return base.slice(idx + 1).toLowerCase().replace(/[^a-z0-9]/g, "");
  }

  function extractUrlBasename(rawUrl) {
    if (!rawUrl || typeof rawUrl !== "string") return "";
    try {
      const u = new URL(rawUrl);
      const seg = decodeURIComponent(u.pathname.split("/").filter(Boolean).pop() || "");
      if (seg && seg.includes(".") && !/^videoplayback/i.test(seg) && !/^(index|master)\.(m3u8|mpd)$/i.test(seg)) {
        return seg.replace(/[<>:"/\\|?*]+/g, "_").trim();
      }
    } catch {
      // Ignore
    }
    return "";
  }

  function inferExtFromMimeOrUrl(mime = "", url = "", fallbackAudio = false) {
    const urlExt = extractUrlExtension(url);
    if (urlExt && (AUDIO_EXT_SET.has(urlExt) || VIDEO_EXT_SET.has(urlExt))) {
      return urlExt;
    }
    const ct = String(mime || "").split(";")[0].trim().toLowerCase();
    if (ct === "audio/mpeg" || ct === "audio/mp3") return "mp3";
    if (ct === "audio/mp4" || ct === "audio/x-m4a" || ct === "audio/m4a") return "m4a";
    if (ct === "audio/aac" || ct === "audio/aacp") return "aac";
    if (ct === "audio/ogg" || ct === "application/ogg") return "ogg";
    if (ct === "audio/opus") return "opus";
    if (ct === "audio/flac" || ct === "audio/x-flac") return "flac";
    if (ct === "audio/wav" || ct === "audio/x-wav" || ct === "audio/wave" || ct === "audio/vnd.wave") return "wav";
    if (ct === "audio/webm") return "weba";
    if (ct.includes("mpegurl")) return "m3u8";
    if (ct.includes("dash")) return "mpd";
    if (ct === "video/webm") return "webm";
    return fallbackAudio ? "mp3" : "mp4";
  }

  function getAttr(el, name) {
    if (!el) return "";
    if (typeof el.getAttribute === "function") return el.getAttribute(name) || "";
    if (el.attributes && typeof el.attributes[name] === "string") return el.attributes[name];
    return "";
  }

  function getMediaElementSources(el) {
    const out = [];
    if (!el) return out;
    const seen = new Set();
    const pushCandidate = (rawUrl, rawType = "") => {
      const resolved = resolveHttpUrl(rawUrl);
      if (!resolved || seen.has(resolved)) return;
      if (resolved.includes("googlevideo.com")) return;
      const ext = extractUrlExtension(resolved);
      if (SEGMENT_EXT_SET.has(ext)) return;
      seen.add(resolved);
      out.push({ url: resolved, type: String(rawType || "").toLowerCase() });
    };

    pushCandidate(el.currentSrc || "");
    pushCandidate(el.src || getAttr(el, "src"), getAttr(el, "type"));

    if (typeof el.querySelectorAll === "function") {
      for (const srcNode of el.querySelectorAll("source")) {
        pushCandidate(srcNode.src || getAttr(srcNode, "src"), srcNode.type || getAttr(srcNode, "type"));
      }
    }
    return out;
  }

  function isAudioMediaElement(el) {
    if (!el?.tagName) return false;
    const tag = el.tagName.toUpperCase();
    if (tag === "AUDIO") return true;
    if (tag === "YTMUSIC-PLAYER" || tag === "YTMUSIC-PLAYER-BAR") return true;
    if (tag === "VIDEO") {
      if (isYouTubeMusicHost()) return true;
      // Standalone browser audio document renders <video name="media"> with 0x0 video frames
      const hasVideoDims = Number(el.videoWidth) > 0 || Number(el.videoHeight) > 0;
      if (!hasVideoDims) {
        const sources = getMediaElementSources(el);
        if (
          sources.some(
            (s) => s.type.startsWith("audio/") || AUDIO_EXT_SET.has(extractUrlExtension(s.url))
          )
        ) {
          return true;
        }
      }
    }
    return false;
  }

  function isSubtitleMediaItem(item) {
    if (!item) return false;
    if (item.isSubtitle || item.is_subtitle) return true;
    const ext = String(item.ext || extractUrlExtension(item.url || "")).toLowerCase();
    if (SUBTITLE_EXT_SET.has(ext)) return true;
    const ct = String(item.contentType || "").toLowerCase();
    return ct === "text/vtt" || ct === "application/x-subrip" || ct === "text/x-ssa" || ct === "text/x-ass";
  }

  function isAudioMediaItem(item) {
    if (!item) return false;
    if (isSubtitleMediaItem(item)) return false;
    if (item.isAudio || item.is_audio) return true;
    const ext = String(item.ext || extractUrlExtension(item.url || "")).toLowerCase();
    if (AUDIO_EXT_SET.has(ext)) return true;
    const ct = String(item.contentType || "").toLowerCase();
    return ct.startsWith("audio/") || ct === "application/ogg";
  }

  function collectMediaElementsDeep(root) {
    const found = [];
    if (!root || typeof root.querySelectorAll !== "function") return found;
    for (const el of root.querySelectorAll("video, audio")) {
      found.push(el);
    }
    for (const node of root.querySelectorAll("*")) {
      if (node?.shadowRoot && node !== host) {
        found.push(...collectMediaElementsDeep(node.shadowRoot));
      }
    }
    return found;
  }

  function collectDomAudioItems() {
    if (isYouTubeHost()) return [];
    const results = [];
    const seen = new Set();

    for (const el of collectMediaElementsDeep(doc)) {
      if (!isAudioMediaElement(el)) continue;
      for (const s of getMediaElementSources(el)) {
        if (seen.has(s.url)) continue;
        seen.add(s.url);
        const ext = inferExtFromMimeOrUrl(s.type, s.url, true);
        const baseName = extractUrlBasename(s.url);
        const trackTitle = getAttr(el, "title") || getAttr(el, "aria-label") || doc.title || "audio";
        results.push({
          url: s.url,
          ext,
          contentType: s.type || `audio/${ext}`,
          size: 0,
          isAudio: true,
          filename: baseName || `${sanitizeTitle(trackTitle, "audio")}.${ext}`,
        });
      }
    }

    // Check Resource Timing entries for detached new Audio(url) or cached audio fetches
    if (typeof performance !== "undefined" && typeof performance.getEntriesByType === "function") {
      try {
        const entries = performance.getEntriesByType("resource") || [];
        for (const entry of entries) {
          const rUrl = resolveHttpUrl(entry?.name || "");
          if (!rUrl || seen.has(rUrl) || rUrl.includes("googlevideo.com")) continue;
          const ext = extractUrlExtension(rUrl);
          if (SEGMENT_EXT_SET.has(ext)) continue;
          const isAudioInitiator = entry.initiatorType === "audio";
          const isExplicitAudioExt = AUDIO_EXT_SET.has(ext);
          if (!isAudioInitiator && !isExplicitAudioExt) continue;
          const transferSize = Number(entry.decodedBodySize || entry.encodedBodySize || entry.transferSize || 0);
          if (transferSize > 0 && transferSize < 4096) continue;
          seen.add(rUrl);
          const resolvedExt = ext && AUDIO_EXT_SET.has(ext) ? ext : "mp3";
          const baseName = extractUrlBasename(rUrl);
          results.push({
            url: rUrl,
            ext: resolvedExt,
            contentType: `audio/${resolvedExt}`,
            size: transferSize > 0 ? transferSize : 0,
            isAudio: true,
            filename: baseName || `${sanitizeTitle(doc.title, "audio")}.${resolvedExt}`,
          });
        }
      } catch {
        // Ignore timing API restrictions
      }
    }

    return results;
  }

  function collectSubtitleSourcesFromElement(el) {
    const out = [];
    if (!el || typeof el.querySelectorAll !== "function") return out;
    const seen = new Set();
    for (const trackNode of el.querySelectorAll("track")) {
      const resolved = resolveHttpUrl(trackNode.src || getAttr(trackNode, "src"));
      if (!resolved || seen.has(resolved)) continue;
      seen.add(resolved);
      const ext = extractUrlExtension(resolved);
      const resolvedExt = SUBTITLE_EXT_SET.has(ext) ? ext : "vtt";
      const trackLabel = getAttr(trackNode, "label") || "";
      const srclang = getAttr(trackNode, "srclang") || "";
      const baseName = extractUrlBasename(resolved);
      const displayLabel =
        baseName ||
        [trackLabel || "Subtitle", srclang ? `(${srclang})` : ""].filter(Boolean).join(" ");
      out.push({
        url: resolved,
        ext: resolvedExt,
        contentType: resolvedExt === "srt" ? "application/x-subrip" : "text/vtt",
        size: 0,
        isAudio: false,
        isSubtitle: true,
        filename: baseName || `${sanitizeTitle(doc.title, "subtitle")}${srclang ? "." + srclang : ""}.${resolvedExt}`,
        label: displayLabel,
      });
    }
    return out;
  }

  function collectDomSubtitleItems() {
    if (isYouTubeHost()) return [];
    const results = [];
    const seen = new Set();
    const pushItem = (item) => {
      if (!item?.url || seen.has(item.url)) return;
      seen.add(item.url);
      results.push(item);
    };

    for (const el of collectMediaElementsDeep(doc)) {
      for (const s of collectSubtitleSourcesFromElement(el)) {
        pushItem(s);
      }
    }

    if (typeof performance !== "undefined" && typeof performance.getEntriesByType === "function") {
      try {
        const entries = performance.getEntriesByType("resource") || [];
        for (const entry of entries) {
          const rUrl = resolveHttpUrl(entry?.name || "");
          if (!rUrl || seen.has(rUrl)) continue;
          const ext = extractUrlExtension(rUrl);
          if (!SUBTITLE_EXT_SET.has(ext)) continue;
          const transferSize = Number(entry.decodedBodySize || entry.encodedBodySize || entry.transferSize || 0);
          const baseName = extractUrlBasename(rUrl);
          pushItem({
            url: rUrl,
            ext,
            contentType: ext === "srt" ? "application/x-subrip" : "text/vtt",
            size: transferSize > 0 ? transferSize : 0,
            isAudio: false,
            isSubtitle: true,
            filename: baseName || `${sanitizeTitle(doc.title, "subtitle")}.${ext}`,
          });
        }
      } catch {
        // Ignore timing API restrictions
      }
    }
    return results;
  }

  function collectDomVideoItems() {
    if (isYouTubeHost()) return [];
    const results = [];
    const seen = new Set();
    for (const el of collectMediaElementsDeep(doc)) {
      if (isAudioMediaElement(el)) continue;
      for (const s of getMediaElementSources(el)) {
        if (!s?.url || seen.has(s.url)) continue;
        seen.add(s.url);
        const ext = inferExtFromMimeOrUrl(s.type, s.url, false);
        const baseName = extractUrlBasename(s.url);
        results.push({
          url: s.url,
          ext,
          contentType: s.type || (ext === "m3u8" ? "application/vnd.apple.mpegurl" : "video/mp4"),
          size: 0,
          isPlaylist: ext === "m3u8" || ext === "mpd",
          isAudio: false,
          isSubtitle: false,
          filename: baseName || `${sanitizeTitle(doc.title, "video")}.${ext}`,
        });
      }
    }
    return results;
  }

  // Host + Open Shadow DOM construction
  const host = doc.createElement("div");
  host.id = "__opendm_media_panel_host__";
  if (host.style) {
    host.style.position = "fixed";
    host.style.top = "0px";
    host.style.left = "0px";
    host.style.width = "0px";
    host.style.height = "0px";
    host.style.display = "block";
    host.style.visibility = "visible";
    host.style.opacity = "1";
    host.style.zIndex = "2147483647";
    host.style.pointerEvents = "none";
  }

  const shadow = host.attachShadow ? host.attachShadow({ mode: "open" }) : host;

  const styleEl = doc.createElement("style");
  styleEl.textContent = `
    #opendm-panel {
      position: fixed !important;
      display: none;
      font-family: -apple-system, BlinkMacSystemFont, "Segoe UI", Roboto, sans-serif;
      font-size: 12px;
      color: #f8fafc;
      pointer-events: auto !important;
      visibility: visible !important;
      isolation: isolate;
      z-index: 2147483647 !important;
      user-select: none;
    }
    #opendm-bar {
      display: inline-flex;
      align-items: center;
      gap: 6px;
      background: linear-gradient(135deg, #0284c7, #0369a1);
      border: 1px solid rgba(255, 255, 255, 0.25);
      border-radius: 6px;
      box-shadow: 0 4px 14px rgba(0, 0, 0, 0.38);
      padding: 5px 10px;
      cursor: pointer;
      pointer-events: auto !important;
    }
    #opendm-bar:hover {
      background: linear-gradient(135deg, #0ea5e9, #0284c7);
    }
    #opendm-bar.opendm-audio-theme {
      background: linear-gradient(135deg, #0d9488, #0369a1);
    }
    #opendm-bar.opendm-audio-theme:hover {
      background: linear-gradient(135deg, #14b8a6, #0284c7);
    }
    .opendm-icon {
      width: 14px;
      height: 14px;
      border-radius: 2px;
      flex-shrink: 0;
    }
    .opendm-label {
      font-weight: 600;
      white-space: nowrap;
    }
    .opendm-badge {
      background: rgba(15, 23, 42, 0.45);
      border-radius: 10px;
      padding: 1px 6px;
      font-size: 11px;
    }
    .opendm-caret {
      font-size: 10px;
      opacity: 0.9;
    }
    .opendm-close {
      display: none;
      align-items: center;
      justify-content: center;
      margin-left: 2px;
      padding: 0 4px;
      border-radius: 4px;
      font-size: 13px;
      line-height: 1;
      opacity: 0.8;
    }
    .opendm-close:hover {
      opacity: 1;
      background: rgba(15, 23, 42, 0.35);
    }
    #opendm-menu {
      display: none;
      margin-top: 4px;
      min-width: 295px;
      max-width: 380px;
      max-height: 340px;
      overflow-y: auto;
      background: #0f172a;
      border: 1px solid #334155;
      border-radius: 8px;
      box-shadow: 0 10px 25px rgba(0, 0, 0, 0.5);
      padding: 6px;
      pointer-events: auto !important;
    }
    #opendm-menu.opendm-menu-up {
      position: absolute;
      bottom: 100%;
      right: 0;
      margin-top: 0;
      margin-bottom: 4px;
    }
    .opendm-yt-header {
      padding: 2px 4px 6px;
      font-size: 11px;
      font-weight: 600;
      color: #cbd5e1;
      white-space: nowrap;
      overflow: hidden;
      text-overflow: ellipsis;
    }
    .opendm-yt-tabs {
      display: grid;
      grid-template-columns: 1fr 1fr;
      gap: 4px;
      padding: 3px;
      margin-bottom: 6px;
      background: #020617;
      border: 1px solid #334155;
      border-radius: 6px;
    }
    .opendm-yt-tab {
      display: inline-flex;
      align-items: center;
      justify-content: center;
      gap: 5px;
      padding: 5px 8px;
      border: none;
      border-radius: 4px;
      background: transparent;
      color: #94a3b8;
      font-size: 11px;
      font-weight: 600;
      cursor: pointer;
    }
    .opendm-yt-tab:hover:not(.active) {
      color: #f8fafc;
      background: rgba(148, 163, 184, 0.12);
    }
    .opendm-yt-tab.active {
      background: #0ea5e9;
      color: #ffffff;
    }
    .opendm-yt-tab-count {
      font-size: 10px;
      font-weight: 700;
      padding: 1px 5px;
      border-radius: 999px;
      background: rgba(15, 23, 42, 0.45);
    }
    .opendm-yt-list {
      display: flex;
      flex-direction: column;
      gap: 2px;
      max-height: 205px;
      overflow-y: auto;
    }
    .opendm-menu-footer {
      border-top: 1px solid #1e293b;
      margin-top: 5px;
      padding-top: 5px;
      display: flex;
      flex-direction: column;
      gap: 2px;
    }
    .opendm-menu-item {
      display: flex;
      align-items: center;
      justify-content: space-between;
      gap: 10px;
      width: 100%;
      background: transparent;
      border: none;
      border-radius: 5px;
      color: #f1f5f9;
      padding: 7px 9px;
      font-size: 12px;
      text-align: left;
      cursor: pointer;
    }
    .opendm-menu-item:hover {
      background: #1e293b;
    }
    .opendm-item-left {
      display: flex;
      flex-direction: column;
      min-width: 0;
      gap: 2px;
    }
    .opendm-item-main {
      display: flex;
      align-items: center;
      gap: 5px;
      font-weight: 600;
      color: #f8fafc;
    }
    .opendm-item-detail {
      font-size: 11px;
      color: #94a3b8;
      white-space: nowrap;
      overflow: hidden;
      text-overflow: ellipsis;
    }
    .opendm-pill {
      font-size: 10px;
      font-weight: 700;
      padding: 1px 5px;
      border-radius: 4px;
      background: rgba(148, 163, 184, 0.18);
      color: #cbd5e1;
      flex-shrink: 0;
    }
    .opendm-pill-fps {
      background: rgba(14, 165, 233, 0.2);
      color: #7dd3fc;
    }
    .opendm-pill-best {
      background: rgba(34, 197, 94, 0.22);
      color: #86efac;
    }
    .opendm-menu-sub {
      color: #94a3b8;
      font-size: 11px;
      font-weight: 600;
      flex-shrink: 0;
    }
    .opendm-menu-status {
      padding: 8px 10px;
      color: #94a3b8;
      font-size: 12px;
    }
  `;

  const panel = doc.createElement("div");
  panel.id = "opendm-panel";

  const bar = doc.createElement("div");
  bar.id = "opendm-bar";
  bar.setAttribute("role", "button");
  bar.setAttribute("tabindex", "0");

  const icon = doc.createElement("img");
  icon.className = "opendm-icon";
  icon.alt = "";
  if (extApi?.runtime?.getURL) {
    icon.src = extApi.runtime.getURL("images/logo16.png");
  }

  const label = doc.createElement("span");
  label.className = "opendm-label";
  label.textContent = "Download this video";

  const badge = doc.createElement("span");
  badge.className = "opendm-badge";
  badge.style.display = "none";

  const caret = doc.createElement("span");
  caret.className = "opendm-caret";
  caret.textContent = "▾";

  const closeBtn = doc.createElement("span");
  closeBtn.className = "opendm-close";
  closeBtn.textContent = "×";
  closeBtn.setAttribute("title", "Dismiss");

  bar.appendChild(icon);
  bar.appendChild(label);
  bar.appendChild(badge);
  bar.appendChild(caret);
  bar.appendChild(closeBtn);

  const menu = doc.createElement("div");
  menu.id = "opendm-menu";

  panel.appendChild(bar);
  panel.appendChild(menu);
  shadow.appendChild(styleEl);
  shadow.appendChild(panel);

  function mountHost() {
    const targetParent = doc.fullscreenElement || doc.body || doc.documentElement;
    if (!targetParent || !targetParent.appendChild) return;
    const isMenuOpen = menu.style.display === "block";
    const needsMove =
      host.parentNode !== targetParent ||
      (!isMenuOpen && targetParent.lastChild && targetParent.lastChild !== host);
    if (needsMove) {
      targetParent.appendChild(host);
    }
  }
  mountHost();
  doc.addEventListener("fullscreenchange", mountHost);

  let activeVideoEl = null;
  let panelMode = "hidden"; // "hidden" | "hover" | "docked-audio"
  let isAudioContext = false;
  let hideTimer = null;
  let panelEnabled = true;
  let cachedMedia = [];
  let cachedDomAudio = [];
  let cachedDomSubtitles = [];
  let cachedYtOptions = null;
  let cachedYtTitle = "";
  let cachedPlaylistId = "";
  let lastYtUrl = "";
  let lastObservedHref = win.location?.href || "";
  let ytLoading = false;
  let activeYtTab = isYouTubeMusicHost() ? "audio" : "video";
  let dismissedAudioSig = "";
  const reportedSubframeUrls = new Set();

  function setBarVisualMode(audioMode, docked) {
    isAudioContext = Boolean(audioMode);
    label.textContent = isAudioContext ? "Download this audio" : "Download this video";
    bar.className = isAudioContext ? "opendm-audio-theme" : "";
    closeBtn.style.display = docked ? "inline-flex" : "none";
  }

  function computeAudioSignature() {
    if (isYouTubeMusicHost()) {
      const vid = extractYouTubeVideoIdFromUrl(win.location?.href || "");
      return vid ? `ytm:${vid}` : "";
    }
    const urls = [];
    for (const m of cachedMedia) {
      if (m?.url && isAudioMediaItem(m)) urls.push(m.url);
    }
    for (const d of cachedDomAudio) {
      if (d?.url && !urls.includes(d.url)) urls.push(d.url);
    }
    return urls.sort().join("|");
  }

  function hasPageAudio() {
    if (!panelEnabled || !isTopFrame) return false;
    const path = win.location?.pathname || "";
    if (isYouTubeHost() && path.startsWith("/playlist")) return false;
    if (isYouTubeMusicHost()) {
      return Boolean(extractYouTubeVideoIdFromUrl(win.location?.href || ""));
    }
    if (cachedMedia.some((m) => isAudioMediaItem(m))) return true;
    if (cachedDomAudio.length > 0) return true;
    return false;
  }

  function shouldShowDockedAudioPanel() {
    if (!hasPageAudio()) return false;
    const sig = computeAudioSignature();
    if (!sig) return false;
    if (dismissedAudioSig && dismissedAudioSig === sig) return false;
    return true;
  }

  function showDockedAudioPanel() {
    if (!shouldShowDockedAudioPanel()) return false;
    mountHost();
    panelMode = "docked-audio";
    activeVideoEl = null;
    setBarVisualMode(true, true);
    panel.style.top = "72px";
    panel.style.right = "16px";
    panel.style.left = "auto";
    menu.className = "";
    panel.style.display = "block";
    updateBadgeCount();
    if (isYouTubeMusicHost()) {
      void ensureYouTubeFormats();
    }
    return true;
  }

  function syncDockedAudioVisibility() {
    if (!panelEnabled) {
      panel.style.display = "none";
      menu.style.display = "none";
      panelMode = "hidden";
      return;
    }
    if (panelMode === "hover" && panel.style.display === "block") {
      updateBadgeCount();
      return;
    }
    if (shouldShowDockedAudioPanel()) {
      showDockedAudioPanel();
    } else if (panelMode === "docked-audio" && menu.style.display !== "block") {
      panel.style.display = "none";
      panelMode = "hidden";
    }
  }

  closeBtn.addEventListener("click", (ev) => {
    ev.stopPropagation();
    dismissedAudioSig = computeAudioSignature();
    menu.style.display = "none";
    panel.style.display = "none";
    panelMode = "hidden";
  });

  function clearHideTimer() {
    if (hideTimer) {
      clearTimeout(hideTimer);
      hideTimer = null;
    }
  }

  function scheduleHide() {
    clearHideTimer();
    if (panelMode === "docked-audio") return;
    hideTimer = setTimeout(() => {
      if (menu.style.display === "block") return;
      if (shouldShowDockedAudioPanel()) {
        showDockedAudioPanel();
      } else {
        panel.style.display = "none";
        panelMode = "hidden";
      }
    }, 1800);
  }

  function positionOverMedia(mediaEl) {
    if (!isTopFrame && ((win.innerWidth || 0) < 260 || (win.innerHeight || 0) < 160)) {
      return false;
    }
    if (!mediaEl?.getBoundingClientRect) return false;
    const rect = mediaEl.getBoundingClientRect();
    if (!rect) return false;

    const audioEl = isAudioMediaElement(mediaEl);
    const minW = audioEl ? 80 : 120;
    const minH = audioEl ? 20 : 80;
    if (rect.width < minW || rect.height < minH) return false;
    if (rect.bottom < 0 || rect.right < 0 || rect.top > win.innerHeight || rect.left > win.innerWidth) {
      return false;
    }

    if (menu.style.display === "block") return true;
    mountHost();
    let top;
    if (rect.height < 80) {
      // Compact <audio controls> bar: place cleanly above (or below if near top edge) so controls stay unobstructed
      top = rect.top >= 40 ? Math.max(8, Math.round(rect.top - 34)) : Math.max(8, Math.round(rect.bottom + 6));
    } else {
      top = Math.max(8, Math.round(rect.top + 8));
    }
    const rightGap = Math.max(8, Math.round(win.innerWidth - rect.right + 8));
    panel.style.top = `${top}px`;
    panel.style.right = `${rightGap}px`;
    panel.style.left = "auto";
    menu.className = top > (win.innerHeight || 800) - 240 ? "opendm-menu-up" : "";
    panelMode = "hover";
    setBarVisualMode(audioEl, false);
    panel.style.display = "block";
    return true;
  }

  function parseYtResolution(opt) {
    const m = String(opt?.quality || opt?.label || "").match(/(\d{3,4})p/i);
    return m ? parseInt(m[1], 10) : 0;
  }

  function parseYtBitrate(opt) {
    const m = String(opt?.quality || opt?.label || "").match(/(\d+(?:\.\d+)?)\s*k/i);
    return m ? parseFloat(m[1]) : 0;
  }

  function parseYtAudioTrackHint(label) {
    const m = String(label || "").match(/\[Video\s*\+\s*([^\]]+)\]/i);
    return m ? m[1].trim() : "";
  }

  function sortYouTubeVideoOptions(options) {
    return [...options].sort((a, b) => {
      const resDiff = parseYtResolution(b) - parseYtResolution(a);
      if (resDiff !== 0) return resDiff;
      const fpsDiff = (Number(b.fps) || 0) - (Number(a.fps) || 0);
      if (fpsDiff !== 0) return fpsDiff;
      const muxDiff = (b.is_muxed ? 1 : 0) - (a.is_muxed ? 1 : 0);
      if (muxDiff !== 0) return muxDiff;
      const aMp4 = String(a.container || "").toUpperCase() === "MP4" ? 1 : 0;
      const bMp4 = String(b.container || "").toUpperCase() === "MP4" ? 1 : 0;
      if (bMp4 !== aMp4) return bMp4 - aMp4;
      return (Number(b.size) || 0) - (Number(a.size) || 0);
    });
  }

  function sortYouTubeAudioOptions(options) {
    return [...options].sort((a, b) => {
      const brDiff = parseYtBitrate(b) - parseYtBitrate(a);
      if (brDiff !== 0) return brDiff;
      const aM4a = String(a.container || "").toUpperCase() === "M4A" ? 1 : 0;
      const bM4a = String(b.container || "").toUpperCase() === "M4A" ? 1 : 0;
      if (bM4a !== aM4a) return bM4a - aM4a;
      return (Number(b.size) || 0) - (Number(a.size) || 0);
    });
  }

  function buildYouTubeFormatItem(opt, title) {
    const primaryUrl = opt.video_url || opt.url;
    if (!primaryUrl) return null;
    const isAudio = Boolean(opt.is_audio);
    const ext = String(opt.container || (isAudio ? "m4a" : "mp4")).toLowerCase();
    const extUpper = ext.toUpperCase();
    const sizeText = opt.size_str || formatBytes(opt.size);
    const pills = [];
    let mainLabel = "";
    let detail = "";

    if (isAudio) {
      mainLabel = opt.quality || "Audio";
      pills.push({ text: extUpper, cls: "" });
      detail = "Audio Only";
    } else {
      mainLabel = opt.quality || "Video";
      const fps = Number(opt.fps) || 0;
      if (fps > 30) pills.push({ text: `${fps}fps`, cls: "opendm-pill-fps" });
      pills.push({ text: extUpper, cls: "" });
      detail = opt.is_muxed
        ? `Video + ${parseYtAudioTrackHint(opt.label) || "Audio"}`
        : "Progressive";
    }

    return {
      label: opt.label || `${mainLabel} (${extUpper})`,
      mainLabel,
      pills,
      detail,
      sub: sizeText || (isAudio ? "Audio" : extUpper),
      url: primaryUrl,
      audioUrl: opt.audio_url || "",
      userAgent: opt.user_agent || "",
      contentType: isAudio ? `audio/${ext === "webm" ? "webm" : "mp4"}` : "",
      filename: `${title}.${ext}`,
      isAudio,
    };
  }

  function collectYouTubeGroupedItems() {
    const videoItems = [];
    const audioItems = [];
    const seen = new Set();

    if (Array.isArray(cachedYtOptions) && cachedYtOptions.length > 0) {
      const title = sanitizeTitle(cachedYtTitle || doc.title, isYouTubeMusicHost() ? "audio" : "video");
      for (const opt of sortYouTubeVideoOptions(cachedYtOptions.filter((o) => !o?.is_audio))) {
        const key = (opt.video_url || opt.url || "") + "|" + (opt.audio_url || "");
        if (!opt.video_url && !opt.url) continue;
        if (seen.has(key)) continue;
        seen.add(key);
        const mapped = buildYouTubeFormatItem(opt, title);
        if (mapped) videoItems.push(mapped);
      }
      if (videoItems.length > 0) {
        videoItems[0].pills.push({ text: "Best", cls: "opendm-pill-best" });
      }

      for (const opt of sortYouTubeAudioOptions(cachedYtOptions.filter((o) => Boolean(o?.is_audio)))) {
        const key = (opt.video_url || opt.url || "") + "|" + (opt.audio_url || "");
        if (!opt.video_url && !opt.url) continue;
        if (seen.has(key)) continue;
        seen.add(key);
        const mapped = buildYouTubeFormatItem(opt, title);
        if (mapped) audioItems.push(mapped);
      }
      if (audioItems.length > 0) {
        audioItems[0].pills.push({ text: "Best", cls: "opendm-pill-best" });
      }
    }

    const footerItems = [];
    const pageHref = win.location?.href || "";
    const vid = extractYouTubeVideoIdFromUrl(pageHref);
    const watchUrl = vid ? `https://www.youtube.com/watch?v=${vid}` : pageHref;
    if (watchUrl && !seen.has(watchUrl)) {
      seen.add(watchUrl);
      footerItems.push({
        label: isYouTubeMusicHost()
          ? "Open track in OpenDM (all formats)"
          : "Open video in OpenDM (all qualities)",
        sub: "Direct",
        url: watchUrl,
        audioUrl: "",
        userAgent: "",
        contentType: "",
        filename: "",
        preferSingleVideo: true,
      });
    }

    const plId = cachedPlaylistId || extractYouTubePlaylistIdFromUrl(pageHref);
    if (plId) {
      const plUrl = `https://www.youtube.com/playlist?list=${plId}`;
      if (!seen.has(plUrl)) {
        seen.add(plUrl);
        footerItems.push({
          label: "Open Playlist in OpenDM...",
          sub: "Playlist",
          url: plUrl,
          audioUrl: "",
          userAgent: "",
          contentType: "",
          filename: "",
          preferSingleVideo: false,
        });
      }
    }

    return { videoItems, audioItems, footerItems };
  }

  function orderYouTubeOptions(options) {
    if (!Array.isArray(options) || options.length === 0) return [];
    const audioOpts = sortYouTubeAudioOptions(options.filter((o) => Boolean(o?.is_audio)));
    const videoOpts = sortYouTubeVideoOptions(options.filter((o) => !o?.is_audio));
    if (isYouTubeMusicHost() || isAudioContext) {
      return [...audioOpts, ...videoOpts];
    }
    return [...videoOpts, ...audioOpts];
  }

  function collectCandidateItems() {
    if (isYouTubeHost()) {
      const { videoItems, audioItems, footerItems } = collectYouTubeGroupedItems();
      const ordered = (isYouTubeMusicHost() || isAudioContext)
        ? [...audioItems, ...videoItems]
        : [...videoItems, ...audioItems];
      return [...ordered, ...footerItems];
    }

    const items = [];
    const seen = new Set();

    // Order sniffed streams: newest first when in audio mode, with audio prioritized in audio context
    const orderedMedia = [...cachedMedia];
    if (isAudioContext) {
      orderedMedia.sort((a, b) => {
        const aAud = isAudioMediaItem(a) ? 1 : 0;
        const bAud = isAudioMediaItem(b) ? 1 : 0;
        if (aAud !== bAud) return bAud - aAud;
        return (Number(b?.discoveredAt) || 0) - (Number(a?.discoveredAt) || 0);
      });
    }

    for (const m of orderedMedia) {
      if (!m?.url || seen.has(m.url)) continue;
      seen.add(m.url);
      const itemSubtitle = isSubtitleMediaItem(m);
      const itemAudio = !itemSubtitle && isAudioMediaItem(m);
      const extUpper = (m.ext || (itemSubtitle ? "VTT" : itemAudio ? "MP3" : "MP4")).toUpperCase();
      const streamTag =
        m.streamType === "dash" || extUpper === "MPD"
          ? "DASH"
          : m.streamType === "hls" || extUpper === "M3U8"
            ? "HLS"
            : extUpper;
      const sizeStr = formatBytes(m.size);
      const qStr = m.quality ? String(m.quality) : "";
      items.push({
        label: m.label || m.filename || `${streamTag} ${itemSubtitle ? "Subtitle" : itemAudio ? "Audio" : "Stream"}`,
        sub: itemSubtitle
          ? [sizeStr, qStr, extUpper, "Subtitle"].filter(Boolean).join(" • ")
          : itemAudio
            ? [sizeStr, qStr, streamTag].filter(Boolean).join(" • ") || "Audio"
            : [sizeStr, qStr, streamTag].filter(Boolean).join(" • ") || streamTag,
        url: m.url,
        audioUrl: "",
        userAgent: "",
        referer: m.referer || "",
        contentType: m.contentType || "",
        filename: m.filename || "",
        headers: m.headers && typeof m.headers === "object" ? m.headers : null,
        isAudio: itemAudio,
        isSubtitle: itemSubtitle,
      });
    }

    // Hovered media element direct sources (<video>, <audio>, child <source>, and <track> subtitles)
    if (activeVideoEl) {
      const activeIsAudio = isAudioMediaElement(activeVideoEl);
      for (const s of getMediaElementSources(activeVideoEl)) {
        if (seen.has(s.url)) continue;
        seen.add(s.url);
        const ext = inferExtFromMimeOrUrl(s.type, s.url, activeIsAudio);
        const baseName = extractUrlBasename(s.url);
        items.push({
          label: baseName || (activeIsAudio ? "Current HTML5 Audio" : "Current HTML5 Video"),
          sub: activeIsAudio ? ext.toUpperCase() || "Audio" : "Video",
          url: s.url,
          audioUrl: "",
          userAgent: "",
          contentType: s.type || (activeIsAudio ? `audio/${ext}` : ""),
          filename: baseName || `${sanitizeTitle(doc.title, activeIsAudio ? "audio" : "video")}.${ext}`,
          isAudio: activeIsAudio,
        });
      }
      for (const sub of collectSubtitleSourcesFromElement(activeVideoEl)) {
        if (seen.has(sub.url)) continue;
        seen.add(sub.url);
        const extUpper = (sub.ext || "VTT").toUpperCase();
        items.push({
          label: sub.label || sub.filename || `${extUpper} Subtitle`,
          sub: `${extUpper} • Subtitle`,
          url: sub.url,
          audioUrl: "",
          userAgent: "",
          contentType: sub.contentType || "text/vtt",
          filename: sub.filename || "",
          isAudio: false,
          isSubtitle: true,
        });
      }
    }

    // Page-wide DOM <audio> and Resource Timing audio sources
    for (const d of cachedDomAudio) {
      if (!d?.url || seen.has(d.url)) continue;
      seen.add(d.url);
      const extUpper = (d.ext || "MP3").toUpperCase();
      const sizeStr = formatBytes(d.size);
      items.push({
        label: d.filename || `${extUpper} Audio`,
        sub: [sizeStr, extUpper].filter(Boolean).join(" • ") || "Audio",
        url: d.url,
        audioUrl: "",
        userAgent: "",
        contentType: d.contentType || "",
        filename: d.filename || "",
        isAudio: true,
      });
    }

    // Page-wide DOM <track> and Resource Timing subtitle sources (.vtt, .srt, .ass, .ssa)
    for (const sub of cachedDomSubtitles) {
      if (!sub?.url || seen.has(sub.url)) continue;
      seen.add(sub.url);
      const extUpper = (sub.ext || "VTT").toUpperCase();
      const sizeStr = formatBytes(sub.size);
      items.push({
        label: sub.label || sub.filename || `${extUpper} Subtitle`,
        sub: [sizeStr, extUpper, "Subtitle"].filter(Boolean).join(" • "),
        url: sub.url,
        audioUrl: "",
        userAgent: "",
        contentType: sub.contentType || "text/vtt",
        filename: sub.filename || "",
        isAudio: false,
        isSubtitle: true,
      });
    }

    return items;
  }

  function createMenuItemButton(item) {
    const btn = doc.createElement("button");
    btn.type = "button";
    btn.className = "opendm-menu-item";

    if (item.mainLabel) {
      const left = doc.createElement("div");
      left.className = "opendm-item-left";

      const mainRow = doc.createElement("div");
      mainRow.className = "opendm-item-main";

      const titleText = doc.createElement("span");
      titleText.textContent = item.mainLabel;
      mainRow.appendChild(titleText);

      if (Array.isArray(item.pills)) {
        for (const p of item.pills) {
          if (!p?.text) continue;
          const pill = doc.createElement("span");
          pill.className = p.cls ? `opendm-pill ${p.cls}` : "opendm-pill";
          pill.textContent = p.text;
          mainRow.appendChild(pill);
        }
      }

      left.appendChild(mainRow);

      if (item.detail) {
        const det = doc.createElement("div");
        det.className = "opendm-item-detail";
        det.textContent = item.detail;
        left.appendChild(det);
      }

      btn.appendChild(left);
    } else {
      const titleSpan = doc.createElement("span");
      titleSpan.textContent = item.label;
      btn.appendChild(titleSpan);
    }

    const subSpan = doc.createElement("span");
    subSpan.className = "opendm-menu-sub";
    subSpan.textContent = item.sub || "";

    btn.appendChild(subSpan);
    btn.addEventListener("click", (ev) => {
      ev.stopPropagation();
      menu.style.display = "none";
      void sendMessageAsync({
        type: "OPENDM_DOWNLOAD",
        url: item.url,
        audioUrl: item.audioUrl || "",
        userAgent: item.userAgent || "",
        referer: item.referer || "",
        contentType: item.contentType || "",
        filename: item.filename || "",
        ...(item.headers && typeof item.headers === "object" ? { headers: item.headers } : {}),
        pageUrl: win.location?.href || "",
        pageTitle: doc.title || "",
        preferSingleVideo: Boolean(item.preferSingleVideo),
      }).then((resp) => {
        if (resp && resp.status === "error") {
          while (menu.firstChild) menu.removeChild(menu.firstChild);
          const errRow = doc.createElement("div");
          errRow.className = "opendm-menu-status";
          errRow.textContent = resp.message || "Could not connect to or start OpenDM";
          menu.appendChild(errRow);
          menu.style.display = "block";
        }
      });
    });
    return btn;
  }

  function renderYouTubeMenu() {
    if (ytLoading) {
      const st = doc.createElement("div");
      st.className = "opendm-menu-status";
      st.textContent = isAudioContext
        ? "Loading audio & video formats from OpenDM..."
        : "Loading video & audio formats from OpenDM...";
      menu.appendChild(st);
    }

    const { videoItems, audioItems, footerItems } = collectYouTubeGroupedItems();

    if (activeYtTab === "video" && videoItems.length === 0 && audioItems.length > 0) {
      activeYtTab = "audio";
    } else if (activeYtTab === "audio" && audioItems.length === 0 && videoItems.length > 0) {
      activeYtTab = "video";
    }

    if (cachedYtTitle) {
      const hdr = doc.createElement("div");
      hdr.className = "opendm-yt-header";
      hdr.textContent = sanitizeTitle(cachedYtTitle, "YouTube");
      menu.appendChild(hdr);
    }

    const tabsBar = doc.createElement("div");
    tabsBar.className = "opendm-yt-tabs";
    tabsBar.setAttribute("role", "tablist");

    const buildTabBtn = (tabKey, text, count) => {
      const tBtn = doc.createElement("button");
      tBtn.type = "button";
      tBtn.className = activeYtTab === tabKey ? "opendm-yt-tab active" : "opendm-yt-tab";
      tBtn.setAttribute("role", "tab");
      tBtn.setAttribute("data-yt-tab", tabKey);
      tBtn.setAttribute("aria-selected", activeYtTab === tabKey ? "true" : "false");

      const lblSpan = doc.createElement("span");
      lblSpan.textContent = text;
      const cntSpan = doc.createElement("span");
      cntSpan.className = "opendm-yt-tab-count";
      cntSpan.textContent = String(count);

      tBtn.appendChild(lblSpan);
      tBtn.appendChild(cntSpan);
      tBtn.addEventListener("click", (ev) => {
        ev.stopPropagation();
        if (activeYtTab !== tabKey) {
          activeYtTab = tabKey;
          renderMenu();
        }
      });
      return tBtn;
    };

    tabsBar.appendChild(buildTabBtn("video", "Video", videoItems.length));
    tabsBar.appendChild(buildTabBtn("audio", "Audio Only", audioItems.length));
    menu.appendChild(tabsBar);

    const listBox = doc.createElement("div");
    listBox.className = "opendm-yt-list";

    const activeItems = activeYtTab === "audio" ? audioItems : videoItems;
    if (activeItems.length === 0) {
      if (!ytLoading) {
        const empty = doc.createElement("div");
        empty.className = "opendm-menu-status";
        empty.textContent =
          activeYtTab === "audio"
            ? "No audio-only formats available for this video."
            : "No video formats available for this item.";
        listBox.appendChild(empty);
      }
    } else {
      for (const item of activeItems) {
        listBox.appendChild(createMenuItemButton(item));
      }
    }
    menu.appendChild(listBox);

    if (footerItems.length > 0) {
      const footer = doc.createElement("div");
      footer.className = "opendm-menu-footer";
      for (const item of footerItems) {
        footer.appendChild(createMenuItemButton(item));
      }
      menu.appendChild(footer);
    }
  }

  function renderMenu() {
    while (menu.firstChild) menu.removeChild(menu.firstChild);

    if (isYouTubeHost()) {
      renderYouTubeMenu();
      return;
    }

    const items = collectCandidateItems();
    if (items.length === 0) {
      const empty = doc.createElement("div");
      empty.className = "opendm-menu-status";
      empty.textContent = isAudioContext
        ? "Play audio briefly to capture stream..."
        : "Play video briefly to capture media stream...";
      menu.appendChild(empty);
      return;
    }

    for (const item of items) {
      menu.appendChild(createMenuItemButton(item));
    }
  }

  function updateBadgeCount() {
    const items = collectCandidateItems();
    let count = items.length;
    if (isYouTubeHost()) {
      count = cachedYtOptions ? cachedYtOptions.length : 0;
    } else if (panelMode === "docked-audio") {
      const audioCount = items.filter((i) => i.isAudio).length;
      if (audioCount > 0) count = audioCount;
    }
    if (count > 0) {
      badge.textContent = String(count);
      badge.style.display = "inline-block";
    } else {
      badge.style.display = "none";
    }
  }

  function refreshDomAudioAndReport() {
    cachedDomAudio = collectDomAudioItems();
    cachedDomSubtitles = collectDomSubtitleItems();
    if (!isTopFrame) {
      const domItems = [...cachedDomAudio, ...cachedDomSubtitles, ...collectDomVideoItems()];
      const unreported = domItems.filter((item) => {
        if (!item?.url || reportedSubframeUrls.has(item.url)) return false;
        reportedSubframeUrls.add(item.url);
        return true;
      });
      if (unreported.length > 0) {
        void sendMessageAsync({
          type: "OPENDM_REPORT_DOM_MEDIA",
          items: unreported,
        });
      }
      return;
    }
    syncDockedAudioVisibility();
    if (menu.style.display === "block") renderMenu();
  }

  async function refreshPanelState() {
    const data = await sendMessageAsync({
      type: "OPENDM_GET_PANEL_DATA",
      pageUrl: win.location?.href || "",
    });
    if (!data) return;
    panelEnabled = Boolean(data.enabled && data.captureMedia && !data.siteDisabled);
    if (!panelEnabled) {
      panel.style.display = "none";
      menu.style.display = "none";
      panelMode = "hidden";
      return;
    }
    if (Array.isArray(data.media)) {
      cachedMedia = data.media;
    }
    cachedPlaylistId = data.isYouTubePlaylist && data.playlistId ? data.playlistId : "";
    refreshDomAudioAndReport();
    updateBadgeCount();
  }

  async function ensureYouTubeFormats() {
    const currentUrl = win.location?.href || "";
    if (!isYouTubeHost() || !currentUrl) return;
    if (!extractYouTubeVideoIdFromUrl(currentUrl)) return;
    if (lastYtUrl === currentUrl && cachedYtOptions) return;
    lastYtUrl = currentUrl;
    cachedYtOptions = null;
    cachedYtTitle = "";
    ytLoading = true;
    if (menu.style.display === "block") renderMenu();

    const resp = await sendMessageAsync({
      type: "OPENDM_EXTRACT_YOUTUBE",
      url: currentUrl,
    });
    ytLoading = false;
    if (resp?.status === "ok" && Array.isArray(resp.options)) {
      cachedYtOptions = resp.options;
      cachedYtTitle = resp.title || "";
      updateBadgeCount();
    }
    if (menu.style.display === "block") renderMenu();
  }

  bar.addEventListener("click", (ev) => {
    ev.stopPropagation();
    const isOpen = menu.style.display === "block";
    if (isOpen) {
      menu.style.display = "none";
      return;
    }
    refreshDomAudioAndReport();
    menu.style.display = "block";
    renderMenu();
    if (isYouTubeHost()) {
      void ensureYouTubeFormats();
    } else {
      void refreshPanelState().then(() => {
        if (menu.style.display === "block") renderMenu();
      });
    }
  });

  bar.addEventListener("keydown", (ev) => {
    if (ev.key === "Enter" || ev.key === " ") {
      ev.preventDefault();
      bar.click();
    }
  });

  panel.addEventListener("mouseenter", clearHideTimer);
  panel.addEventListener("mouseleave", scheduleHide);

  // Stop pointer/mouse/touch events from leaking to host-page players/overlays (e.g. Facebook Reels/feed)
  for (const evName of ["pointerdown", "pointerup", "mousedown", "mouseup", "touchstart", "dblclick", "contextmenu"]) {
    panel.addEventListener(evName, (ev) => {
      if (typeof ev?.stopPropagation === "function") ev.stopPropagation();
    });
  }

  doc.addEventListener("click", (ev) => {
    const path = ev.composedPath ? ev.composedPath() : [];
    if (!path.includes(host) && !path.includes(panel)) {
      menu.style.display = "none";
    }
  });

  // 3-tier video & audio hit detection (Shadow DOM composedPath -> elementsFromPoint -> bounding-rect fallback)
  function findMediaUnderCursor(ev) {
    const x = ev.clientX;
    const y = ev.clientY;
    const isMedia = (n) => {
      if (!n?.tagName) return false;
      if (/^(VIDEO|AUDIO)$/i.test(n.tagName)) return true;
      if (isYouTubeMusicHost() && /^(YTMUSIC-PLAYER|YTMUSIC-PLAYER-BAR)$/i.test(n.tagName)) return true;
      return false;
    };

    if (typeof ev.composedPath === "function") {
      for (const node of ev.composedPath()) {
        if (isMedia(node)) return node;
      }
    }

    if (typeof doc.elementsFromPoint === "function" && Number.isFinite(x) && Number.isFinite(y)) {
      for (const node of doc.elementsFromPoint(x, y)) {
        if (isMedia(node)) return node;
        if (node?.shadowRoot && node !== host && typeof node.shadowRoot.querySelectorAll === "function") {
          const shadowMedia = node.shadowRoot.querySelectorAll("video, audio");
          if (shadowMedia.length > 0) return shadowMedia[0];
        }
        if (typeof node?.querySelector === "function") {
          const inner = node.querySelector("video, audio");
          if (inner) return inner;
        } else if (typeof node?.querySelectorAll === "function") {
          const innerList = node.querySelectorAll("video, audio");
          if (innerList.length > 0) return innerList[0];
        }
      }
    }

    if (typeof doc.querySelectorAll === "function" && Number.isFinite(x) && Number.isFinite(y)) {
      for (const el of collectMediaElementsDeep(doc)) {
        const r = el.getBoundingClientRect?.();
        if (!r) continue;
        const audioEl = isAudioMediaElement(el);
        const minW = audioEl ? 80 : 120;
        const minH = audioEl ? 20 : 80;
        if (r.width >= minW && r.height >= minH && x >= r.left && x <= r.right && y >= r.top && y <= r.bottom) {
          return el;
        }
      }
    }
    return null;
  }

  let lastCheckTs = 0;
  doc.addEventListener(
    "mousemove",
    (ev) => {
      if (!panelEnabled) return;
      const path = ev?.composedPath ? ev.composedPath() : [];
      if (path.includes(host) || path.includes(panel)) {
        clearHideTimer();
        return;
      }
      if (menu.style.display === "block") {
        clearHideTimer();
        return;
      }
      const now = Date.now();
      if (now - lastCheckTs < 60) return;
      lastCheckTs = now;

      const mediaEl = findMediaUnderCursor(ev);
      if (mediaEl && positionOverMedia(mediaEl)) {
        activeVideoEl = mediaEl;
        clearHideTimer();
        updateBadgeCount();
        scheduleHide();
      }
    },
    { passive: true }
  );

  // Capture-phase media lifecycle listeners (play & loadedmetadata do not bubble)
  function handleMediaPlaybackEvent(ev) {
    if (!panelEnabled) return;
    checkNavigationChange();
    const target = ev?.target;
    if (target && isAudioMediaElement(target)) {
      dismissedAudioSig = "";
    }
    refreshDomAudioAndReport();
  }
  doc.addEventListener("play", handleMediaPlaybackEvent, true);
  doc.addEventListener("loadedmetadata", handleMediaPlaybackEvent, true);

  if (typeof MutationObserver === "function" && (doc.documentElement || doc.body)) {
    let mutTimer = null;
    const observer = new MutationObserver(() => {
      if (!panelEnabled || mutTimer) return;
      mutTimer = setTimeout(() => {
        mutTimer = null;
        checkNavigationChange();
        refreshDomAudioAndReport();
      }, 350);
      mutTimer?.unref?.();
    });
    try {
      observer.observe(doc.documentElement || doc.body, {
        childList: true,
        subtree: true,
        attributes: true,
        attributeFilter: ["src"],
      });
    } catch {
      // Ignore observer errors on detached documents
    }
  }

  extApi?.runtime?.onMessage?.addListener((msg) => {
    if (msg?.type === "OPENDM_MEDIA_UPDATE" && Array.isArray(msg.media)) {
      if (win.location?.href && win.location.href !== lastObservedHref) {
        lastObservedHref = win.location.href;
        clearHideTimer();
        activeVideoEl = null;
        dismissedAudioSig = "";
        menu.style.display = "none";
        panelMode = "hidden";
      }
      cachedMedia = msg.media;
      syncDockedAudioVisibility();
      updateBadgeCount();
      if (menu.style.display === "block") renderMenu();
    } else if (msg?.type === "OPENDM_SETTINGS_UPDATED") {
      void refreshPanelState();
    }
  });

  function handleNavigate() {
    lastObservedHref = win.location?.href || "";
    clearHideTimer();
    activeVideoEl = null;
    dismissedAudioSig = "";
    menu.style.display = "none";
    panel.style.display = "none";
    panelMode = "hidden";
    if (isYouTubeHost()) {
      cachedYtOptions = null;
      cachedYtTitle = "";
      lastYtUrl = "";
      activeYtTab = isYouTubeMusicHost() ? "audio" : "video";
      cachedPlaylistId = extractYouTubePlaylistIdFromUrl(lastObservedHref);
    }
    void refreshPanelState();
  }

  function checkNavigationChange() {
    const cur = win.location?.href || "";
    if (cur && cur !== lastObservedHref) {
      handleNavigate();
    }
  }

  win.addEventListener?.("popstate", handleNavigate);
  doc.addEventListener?.("yt-navigate-finish", handleNavigate);
  doc.addEventListener?.("yt-page-data-updated", checkNavigationChange);

  const navWatchTimer = setInterval(checkNavigationChange, 1200);
  navWatchTimer?.unref?.();

  void refreshPanelState();
})();

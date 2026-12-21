import { ext } from "../shared/ext_api.js";
import { formatBytes } from "../shared/filter_rules.js";

const el = (id) => document.getElementById(id);

let currentState = null;
let activeYtTab = "video";
let ytVideoItems = [];
let ytAudioItems = [];
let ytVideoTitle = "";
let ytFormatsLoaded = false;

function sendBg(msg) {
  return ext.runtime.sendMessage(msg);
}

function showFeedback(text) {
  const node = el("feedback");
  node.textContent = text;
  node.classList.remove("hidden");
}

function renderHostStatus(hostStatus) {
  const dot = el("host-dot");
  const txt = el("host-status-text");
  const help = el("host-help");
  const launchBtn = el("btn-launch");

  dot.className = "dot";
  const verEl = el("version-info");
  const extVersion = ext?.runtime?.getManifest?.()?.version || "";
  const hostVersion = hostStatus?.host_version || "";
  if (verEl) {
    const majorMinor = (v) => String(v || "").replace(/^v/i, "").split(".").slice(0, 2).join(".");
    if (extVersion && hostVersion) {
      const mismatch = majorMinor(extVersion) !== majorMinor(hostVersion);
      verEl.textContent = mismatch
        ? `Ext v${extVersion} / Host v${hostVersion} (version mismatch — update recommended)`
        : `Ext v${extVersion} • Host v${hostVersion}`;
      verEl.classList.remove("hidden");
    } else if (extVersion) {
      verEl.textContent = `Ext v${extVersion}`;
      verEl.classList.remove("hidden");
    } else {
      verEl.classList.add("hidden");
    }
  }
  if (hostStatus?.connected) {
    if (hostStatus.app_running) {
      dot.classList.add("dot-ok");
      txt.textContent = "OpenDM desktop app connected";
      help.classList.add("hidden");
      launchBtn.textContent = "Running";
      launchBtn.disabled = true;
    } else {
      dot.classList.add("dot-warn");
      txt.textContent = "Native host ready (desktop app standby)";
      help.classList.add("hidden");
      launchBtn.textContent = "Launch App";
      launchBtn.disabled = false;
    }
  } else {
    dot.classList.add("dot-err");
    txt.textContent = "OpenDM native host not detected";
    help.textContent =
      hostStatus?.error ||
      "Open OpenDM Settings -> Register Browser Extension Host (or run install_native_host.sh on Linux).";
    help.classList.remove("hidden");
    launchBtn.textContent = "Retry";
    launchBtn.disabled = false;
  }
}

function parseResolutionNumber(opt) {
  const m = String(opt?.quality || opt?.label || "").match(/(\d{3,4})p/i);
  return m ? parseInt(m[1], 10) : 0;
}

function parseBitrateNumber(opt) {
  const m = String(opt?.quality || opt?.label || "").match(/(\d+(?:\.\d+)?)\s*k/i);
  return m ? parseFloat(m[1]) : 0;
}

function parseAudioHintFromLabel(label) {
  const m = String(label || "").match(/\[Video\s*\+\s*([^\]]+)\]/i);
  return m ? m[1].trim() : "";
}

function sortVideoOptions(options) {
  return [...options].sort((a, b) => {
    const resDiff = parseResolutionNumber(b) - parseResolutionNumber(a);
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

function sortAudioOptions(options) {
  return [...options].sort((a, b) => {
    const brDiff = parseBitrateNumber(b) - parseBitrateNumber(a);
    if (brDiff !== 0) return brDiff;
    const aM4a = String(a.container || "").toUpperCase() === "M4A" ? 1 : 0;
    const bM4a = String(b.container || "").toUpperCase() === "M4A" ? 1 : 0;
    if (bM4a !== aM4a) return bM4a - aM4a;
    return (Number(b.size) || 0) - (Number(a.size) || 0);
  });
}

function buildPill(text, extraClass = "") {
  const pill = document.createElement("span");
  pill.className = extraClass ? `fmt-pill ${extraClass}` : "fmt-pill";
  pill.textContent = text;
  return pill;
}

function createMediaRow({ title, pills = [], subtitle, onDownload }) {
  const row = document.createElement("div");
  row.className = "media-item";

  const meta = document.createElement("div");
  meta.className = "media-meta";

  const titleRow = document.createElement("div");
  titleRow.className = "media-title-row";

  const t = document.createElement("div");
  t.className = "media-title";
  t.textContent = title;
  titleRow.appendChild(t);

  for (const p of pills) {
    if (p?.text) titleRow.appendChild(buildPill(p.text, p.cls || ""));
  }

  const sub = document.createElement("div");
  sub.className = "media-sub";
  sub.textContent = subtitle;

  meta.appendChild(titleRow);
  meta.appendChild(sub);

  const btn = document.createElement("button");
  btn.type = "button";
  btn.className = "btn btn-primary btn-xs";
  btn.textContent = "Download";
  btn.addEventListener("click", onDownload);

  row.appendChild(meta);
  row.appendChild(btn);
  return row;
}

async function dispatchDownload(item) {
  const isAudio = Boolean(item.isAudio || item.is_audio);
  showFeedback("Sending to OpenDM...");
  const resp = await sendBg({
    type: "OPENDM_DOWNLOAD",
    url: item.video_url || item.url,
    audioUrl: item.audio_url || "",
    userAgent: item.user_agent || "",
    contentType: item.contentType || (isAudio ? `audio/${item.ext === "webm" ? "webm" : "mp4"}` : ""),
    filename: item.suggestedFilename || item.filename || "",
    pageUrl: currentState?.tabUrl || "",
    pageTitle: currentState?.pageTitle || "",
    referer: item.referer || currentState?.tabUrl || "",
    ...(item.headers && typeof item.headers === "object" ? { headers: item.headers } : {}),
    preferSingleVideo: Boolean(currentState?.isYouTube && !item.isPlaylist),
  });
  showFeedback(resp?.status === "error" ? resp.message || "Transfer failed" : "Sent to OpenDM");
}

function updateYouTubeTabUI() {
  const tabsBar = el("yt-tabs");
  const titleEl = el("yt-video-title");
  const btnVideo = el("tab-yt-video");
  const btnAudio = el("tab-yt-audio");

  if (!currentState?.isYouTube || currentState?.isYouTubePurePlaylist) {
    tabsBar.classList.add("hidden");
    titleEl.classList.add("hidden");
    return;
  }

  el("tab-yt-video-count").textContent = String(ytVideoItems.length);
  el("tab-yt-audio-count").textContent = String(ytAudioItems.length);

  if (ytVideoTitle) {
    titleEl.textContent = ytVideoTitle;
    titleEl.classList.remove("hidden");
  } else {
    titleEl.classList.add("hidden");
  }

  tabsBar.classList.remove("hidden");

  const isVideo = activeYtTab === "video";
  btnVideo.classList.toggle("active", isVideo);
  btnAudio.classList.toggle("active", !isVideo);
  btnVideo.setAttribute("aria-selected", isVideo ? "true" : "false");
  btnAudio.setAttribute("aria-selected", !isVideo ? "true" : "false");
}

function renderYouTubeList() {
  const list = el("media-list");
  list.replaceChildren();
  el("btn-fetch-yt").classList.remove("hidden");
  el("media-heading").textContent = "YouTube Formats";
  updateYouTubeTabUI();

  const items = activeYtTab === "audio" ? ytAudioItems : ytVideoItems;

  if (!ytFormatsLoaded && items.length === 0) {
    const empty = document.createElement("p");
    empty.className = "empty-note";
    empty.textContent = "Click 'Fetch Formats' above or open the OpenDM overlay button on the video player.";
    list.appendChild(empty);
    return;
  }

  if (items.length === 0) {
    const empty = document.createElement("p");
    empty.className = "empty-note";
    empty.textContent =
      activeYtTab === "audio"
        ? "No audio-only formats were returned for this video."
        : "No video formats were returned for this item.";
    list.appendChild(empty);
    return;
  }

  items.forEach((item, index) => {
    const isAudio = Boolean(item.is_audio);
    const extUpper = String(item.container || (isAudio ? "M4A" : "MP4")).toUpperCase();
    const sizeText = item.size_str || formatBytes(item.size);
    const pills = [];

    if (isAudio) {
      const bitrateText = item.quality || "Audio";
      pills.push({ text: extUpper });
      if (index === 0) pills.push({ text: "Best", cls: "fmt-pill-best" });
      const subtitle = ["Audio Only", sizeText].filter(Boolean).join(" • ") || "Audio stream";
      list.appendChild(
        createMediaRow({
          title: bitrateText,
          pills,
          subtitle,
          onDownload: () => dispatchDownload(item),
        })
      );
    } else {
      const qualityText = item.quality || "Video";
      const fps = Number(item.fps) || 0;
      if (fps > 30) pills.push({ text: `${fps}fps`, cls: "fmt-pill-fps" });
      pills.push({ text: extUpper });
      if (index === 0) pills.push({ text: "Best", cls: "fmt-pill-best" });

      const streamDetail = item.is_muxed
        ? `Video + ${parseAudioHintFromLabel(item.label) || "Audio"}`
        : "Progressive";
      const subtitle = [sizeText, streamDetail].filter(Boolean).join(" • ");

      list.appendChild(
        createMediaRow({
          title: qualityText,
          pills,
          subtitle,
          onDownload: () => dispatchDownload(item),
        })
      );
    }
  });
}

function renderMediaList(items, isYouTube) {
  if (isYouTube) {
    renderYouTubeList();
    return;
  }

  const list = el("media-list");
  list.replaceChildren();
  el("btn-fetch-yt").classList.add("hidden");
  el("yt-tabs").classList.add("hidden");
  el("yt-video-title").classList.add("hidden");
  el("media-heading").textContent = "Media on this page";

  if (!Array.isArray(items) || items.length === 0) {
    const empty = document.createElement("p");
    empty.className = "empty-note";
    empty.textContent = "No downloadable streams detected on this tab yet.";
    list.appendChild(empty);
    return;
  }

  for (const item of items) {
    const isSubtitle = Boolean(item.isSubtitle || item.is_subtitle);
    const isAudio = !isSubtitle && Boolean(item.isAudio || item.is_audio);
    const defaultExt = isSubtitle ? "VTT" : isAudio ? "MP3" : "MP4";
    const extUpper = (item.ext || defaultExt).toUpperCase();
    const isDash = item.streamType === "dash" || extUpper === "MPD";
    const isHls = item.streamType === "hls" || extUpper === "M3U8";
    const label =
      item.label ||
      item.filename ||
      `${isDash ? "DASH" : isHls ? "HLS" : extUpper} ${isSubtitle ? "Subtitle" : isAudio ? "Audio" : "Stream"}`;
    const sizeText = item.size_str || formatBytes(item.size);
    const pills = [];
    if (item.quality) pills.push({ text: String(item.quality) });
    pills.push({ text: isDash ? "DASH" : isHls ? "HLS" : extUpper });
    const subtitle =
      [isSubtitle ? "Subtitle" : isAudio ? "Audio" : "", sizeText].filter(Boolean).join(" • ") ||
      (isSubtitle ? "Subtitle track" : isDash || isHls ? "Adaptive stream" : "Detected stream");
    list.appendChild(
      createMediaRow({
        title: label,
        pills,
        subtitle,
        onDownload: () => dispatchDownload(item),
      })
    );
  }
}

async function fetchYouTubeFormats() {
  if (!currentState?.tabUrl) return;
  const btn = el("btn-fetch-yt");
  btn.disabled = true;
  btn.textContent = "Loading...";
  try {
    const res = await sendBg({
      type: "OPENDM_EXTRACT_YOUTUBE",
      url: currentState.tabUrl,
      videoId: currentState.videoId || "",
    });
    if (res?.status === "ok" && Array.isArray(res.options)) {
      const title = res.title || currentState.pageTitle || "video";
      ytVideoTitle = title;
      ytFormatsLoaded = true;

      const mapOption = (opt) => {
        const ext = String(opt.container || (opt.is_audio ? "m4a" : "mp4")).toLowerCase();
        return {
          ...opt,
          ext,
          suggestedFilename: `${title}.${ext}`,
        };
      };

      ytVideoItems = sortVideoOptions(res.options.filter((o) => !o?.is_audio)).map(mapOption);
      ytAudioItems = sortAudioOptions(res.options.filter((o) => Boolean(o?.is_audio))).map(mapOption);

      if (activeYtTab === "video" && ytVideoItems.length === 0 && ytAudioItems.length > 0) {
        activeYtTab = "audio";
      } else if (activeYtTab === "audio" && ytAudioItems.length === 0 && ytVideoItems.length > 0) {
        activeYtTab = "video";
      }

      renderYouTubeList();
    } else {
      showFeedback(res?.message || "Could not extract YouTube formats");
    }
  } finally {
    btn.disabled = false;
    btn.textContent = "Refresh";
  }
}

async function init() {
  try {
    currentState = await sendBg({ type: "OPENDM_GET_TAB_STATE" });
  } catch (err) {
    renderHostStatus({ connected: false, app_running: false, error: err?.message });
    showFeedback(err?.message || "Could not initialize extension");
    return;
  }
  if (!currentState) return;

  renderHostStatus(currentState.hostStatus);

  const s = currentState.settings || {};
  el("chk-enabled").checked = Boolean(s.enabled);
  el("chk-intercept").checked = Boolean(s.interceptDownloads);
  el("chk-capture-media").checked = Boolean(s.captureMedia);
  el("chk-skip-start-dialog").checked = Boolean(s.skipStartDialog);

  if (currentState.hostname) {
    el("site-toggle-label").textContent = `Pause on ${currentState.hostname}`;
    el("chk-site-pause").checked = Boolean(currentState.siteDisabled);
  } else {
    el("site-toggle-row").classList.add("hidden");
  }

  if (currentState.isYouTubePlaylist) {
    el("yt-playlist-card").classList.remove("hidden");
    el("yt-playlist-id").textContent = currentState.playlistId || "";
  }

  const isYtMusic = (currentState.hostname || "").toLowerCase() === "music.youtube.com";
  activeYtTab = isYtMusic ? "audio" : "video";

  if (currentState.isYouTubePurePlaylist) {
    el("media-card").classList.add("hidden");
  } else {
    renderMediaList(currentState.media, currentState.isYouTube);
    if (currentState.isYouTube && currentState.videoId) {
      void fetchYouTubeFormats();
    }
  }

  const switchTab = (tab) => {
    if (activeYtTab === tab) return;
    activeYtTab = tab;
    renderYouTubeList();
  };
  el("tab-yt-video").addEventListener("click", () => switchTab("video"));
  el("tab-yt-audio").addEventListener("click", () => switchTab("audio"));
  el("yt-tabs").addEventListener("keydown", (ev) => {
    if (ev.key === "ArrowRight" || ev.key === "ArrowLeft") {
      ev.preventDefault();
      switchTab(activeYtTab === "video" ? "audio" : "video");
      el(activeYtTab === "video" ? "tab-yt-video" : "tab-yt-audio").focus();
    }
  });

  el("chk-enabled").addEventListener("change", async (e) => {
    await sendBg({ type: "OPENDM_UPDATE_SETTINGS", patch: { enabled: e.target.checked } });
  });
  el("chk-intercept").addEventListener("change", async (e) => {
    await sendBg({ type: "OPENDM_UPDATE_SETTINGS", patch: { interceptDownloads: e.target.checked } });
  });
  el("chk-capture-media").addEventListener("change", async (e) => {
    await sendBg({ type: "OPENDM_UPDATE_SETTINGS", patch: { captureMedia: e.target.checked } });
  });
  el("chk-skip-start-dialog").addEventListener("change", async (e) => {
    await sendBg({ type: "OPENDM_UPDATE_SETTINGS", patch: { skipStartDialog: e.target.checked } });
  });
  el("chk-site-pause").addEventListener("change", async () => {
    await sendBg({
      type: "OPENDM_TOGGLE_SITE",
      hostname: currentState.hostname,
      url: currentState.tabUrl,
    });
  });

  el("btn-launch").addEventListener("click", async () => {
    const btn = el("btn-launch");
    btn.disabled = true;
    try {
      const res = await sendBg({ type: "OPENDM_LAUNCH_APP" });
      if (res?.status === "ok") {
        renderHostStatus({ connected: true, app_running: Boolean(res?.app_running) });
      } else {
        renderHostStatus({ connected: false, app_running: false, error: res?.message });
        showFeedback(res?.message || "Could not connect to OpenDM native host");
      }
    } catch (err) {
      renderHostStatus({ connected: false, app_running: false, error: err?.message });
      showFeedback(err?.message || "Could not connect to OpenDM native host");
    }
  });

  el("btn-fetch-yt").addEventListener("click", fetchYouTubeFormats);

  el("btn-open-playlist").addEventListener("click", async () => {
    const btn = el("btn-open-playlist");
    btn.disabled = true;
    showFeedback("Opening Playlist Picker in OpenDM...");
    try {
      const resp = await sendBg({
        type: "OPENDM_DOWNLOAD_PLAYLIST",
        playlistId: currentState?.playlistId || "",
        pageUrl: currentState?.tabUrl || "",
        pageTitle: currentState?.pageTitle || "",
      });
      showFeedback(resp?.status === "error" ? resp.message || "Playlist transfer failed" : "Playlist Picker opened in OpenDM");
    } finally {
      btn.disabled = false;
    }
  });

  el("btn-download-all").addEventListener("click", async () => {
    showFeedback("Scanning page links...");
    const resp = await sendBg({ type: "OPENDM_DOWNLOAD_PAGE_LINKS", selectedOnly: false });
    if (resp?.status === "ok") {
      showFeedback(`Queued ${resp.queued || 0} download(s) in OpenDM`);
    } else {
      showFeedback(resp?.message || "No links queued");
    }
  });
}

void init();

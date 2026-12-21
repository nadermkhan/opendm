import test from "node:test";
import assert from "node:assert/strict";
import crypto from "node:crypto";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { fileURLToPath } from "node:url";

import { buildAllExtensions } from "../extension/scripts/build.mjs";
import {
  DEFAULT_SETTINGS,
  classifyMediaResponse,
  decodeMetaEfgParam,
  extractYouTubePlaylistId,
  extractYouTubeVideoId,
  filterCapturedHeaders,
  isYouTubeAlgorithmicMixId,
  isYouTubePlaylistUrl,
  isYouTubePrivateAccountListId,
  isYouTubePurePlaylistUrl,
  isExpiringSignedUrl,
  parseContentDisposition,
  selectPreferredDownloadUrl,
  shouldInterceptDownload,
  shouldProbeManifestSignature,
  sniffManifestSignature,
  stripByteRangeParams,
} from "../extension/src/shared/filter_rules.js";
import { buildInterceptDownload, buildPromptYouTubePlaylist } from "../extension/src/shared/protocol.js";

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const repoRoot = path.resolve(__dirname, "..");

function deriveChromiumExtensionId(spkiBase64) {
  const der = Buffer.from(spkiBase64, "base64");
  const digest = crypto.createHash("sha256").update(der).digest("hex").slice(0, 32);
  let id = "";
  for (const ch of digest) {
    id += String.fromCharCode("a".charCodeAt(0) + parseInt(ch, 16));
  }
  return id;
}

function readZipEntryNames(zipPath) {
  const buf = fs.readFileSync(zipPath);
  const names = [];
  let offset = 0;
  while (offset + 30 <= buf.length) {
    if (buf.readUInt32LE(offset) !== 0x04034b50) break;
    const method = buf.readUInt16LE(offset + 8);
    const compSize = buf.readUInt32LE(offset + 18);
    const nameLen = buf.readUInt16LE(offset + 26);
    const extraLen = buf.readUInt16LE(offset + 28);
    const name = buf.subarray(offset + 30, offset + 30 + nameLen).toString("utf8");
    names.push({ name, method });
    offset += 30 + nameLen + extraLen + compSize;
  }
  return names;
}

test("Packager generates valid Chromium, Chromium Store, and Firefox targets", (t) => {
  const testDistRoot = fs.mkdtempSync(path.join(os.tmpdir(), "opendm-ext-test-"));
  t.after(() => fs.rmSync(testDistRoot, { recursive: true, force: true }));

  const built = buildAllExtensions(testDistRoot);
  assert.equal(built.length, 3);

  const chromiumManifest = JSON.parse(
    fs.readFileSync(path.join(testDistRoot, "extension/chromium/manifest.json"), "utf8")
  );
  const storeManifest = JSON.parse(
    fs.readFileSync(path.join(testDistRoot, "extension/chromium-store/manifest.json"), "utf8")
  );
  const firefoxManifest = JSON.parse(
    fs.readFileSync(path.join(testDistRoot, "extension/firefox/manifest.json"), "utf8")
  );

  // Chromium dev manifest checks & ID match with native host manifest
  assert.equal(chromiumManifest.manifest_version, 3);
  assert.equal(chromiumManifest.background?.service_worker, "background/index.js");
  assert.equal(chromiumManifest.background?.scripts, undefined);
  assert(chromiumManifest.key, "Chromium dev build must pin deterministic public key");
  const computedId = deriveChromiumExtensionId(chromiumManifest.key);
  assert.equal(computedId, "ekehfpkieofbbgakjbmefknbbabjpoog");

  const chromeNativeHost = JSON.parse(
    fs.readFileSync(path.join(repoRoot, "data/native-messaging/com.opendm.host.chrome.json"), "utf8")
  );
  assert(
    chromeNativeHost.allowed_origins.includes(`chrome-extension://${computedId}/`),
    "Chrome native host allowed_origins must match deterministic extension key ID"
  );

  for (const bannedPerm of ["management", "proxy", "declarativeNetRequest", "scripting", "webNavigation"]) {
    assert(!chromiumManifest.permissions.includes(bannedPerm), `Disallowed permission: ${bannedPerm}`);
  }

  // Chromium Store build checks
  assert.equal(storeManifest.key, undefined, "Store build must NOT contain manifest key");
  assert.equal(storeManifest.background?.service_worker, "background/index.js");

  // Firefox build checks
  assert.equal(firefoxManifest.background?.service_worker, undefined);
  assert.deepEqual(firefoxManifest.background?.scripts, ["background/index.js"]);
  assert(firefoxManifest.permissions.includes("webRequestBlocking"));
  assert.equal(firefoxManifest.browser_specific_settings?.gecko?.id, "extension@opendm.org");

  const firefoxNativeHost = JSON.parse(
    fs.readFileSync(path.join(repoRoot, "data/native-messaging/com.opendm.host.firefox.json"), "utf8")
  );
  assert(firefoxNativeHost.allowed_extensions.includes("extension@opendm.org"));

  // Zip/XPI root layout verification
  for (const archiveName of ["opendm-extension-chromium.zip", "opendm-extension-chromium-store.zip", "opendm_extension.xpi"]) {
    const entries = readZipEntryNames(path.join(testDistRoot, archiveName));
    assert(entries.some((e) => e.name === "manifest.json"), `${archiveName} must contain manifest.json at root depth 0`);
    assert(entries.some((e) => e.name === "popup/popup.html"), `${archiveName} must contain popup/popup.html`);
  }
});

test("Download filtering and media classification handle edge cases cleanly", () => {
  assert.equal(
    shouldInterceptDownload({ url: "blob:https://example.com/123", settings: DEFAULT_SETTINGS }).intercept,
    false
  );
  assert.equal(
    shouldInterceptDownload({ url: "https://example.com/app.js", contentType: "application/javascript", settings: DEFAULT_SETTINGS }).intercept,
    false
  );
  assert.equal(
    shouldInterceptDownload({ url: "https://example.com/dl.php", contentType: "text/html", statusCode: 200, settings: DEFAULT_SETTINGS }).intercept,
    false
  );
  assert.equal(
    shouldInterceptDownload({ url: "https://example.com/dl.php", contentType: "application/octet-stream", isAttachment: true, filename: "movie.mkv", settings: DEFAULT_SETTINGS }).intercept,
    true
  );
  assert.equal(
    shouldInterceptDownload({ url: "https://example.com/movie.mkv", statusCode: 302, settings: DEFAULT_SETTINGS }).intercept,
    false
  );
  assert.equal(
    shouldInterceptDownload({ url: "https://example.com/archive.zip", method: "POST", isAttachment: false, settings: DEFAULT_SETTINGS }).intercept,
    false
  );
  assert.equal(
    shouldInterceptDownload({
      url: "https://cdn.example.com/patch.exe",
      pageUrl: "https://github.com/org/repo",
      settings: { ...DEFAULT_SETTINGS, siteDisabledHosts: ["github.com"] },
    }).intercept,
    false
  );

  // Content-Disposition RFC 5987 decoding
  const cd = parseContentDisposition("attachment; filename*=UTF-8''Little%20Hearts%20(2025).mkv");
  assert.equal(cd.isAttachment, true);
  assert.equal(cd.filename, "Little Hearts (2025).mkv");

  // Media response classification
  assert.equal(classifyMediaResponse({ url: "https://rr1.googlevideo.com/videoplayback?itag=137", contentType: "video/mp4" }), null);
  assert.equal(classifyMediaResponse({ url: "https://cdn.example.com/seg-1.ts", contentType: "video/mp2t", contentLength: 200000 }), null);
  assert.equal(classifyMediaResponse({ url: "https://cdn.example.com/probe.mp4", contentType: "video/mp4", contentLength: 1024 }), null);
  const hls = classifyMediaResponse({ url: "https://cdn.example.com/master.m3u8", contentType: "application/vnd.apple.mpegurl" });
  assert(hls && hls.isPlaylist && hls.ext === "m3u8");
  assert.equal(extractYouTubeVideoId("https://www.youtube.com/shorts/abcDEF12345"), "abcDEF12345");

  // Audio classification: 206 Partial Content range probes, Content-Range total size, Content-Disposition, Ogg & audio HLS
  const partialAudio = classifyMediaResponse({
    url: "https://cdn.music.example.com/stream/track_99",
    statusCode: 206,
    contentType: "audio/mpeg",
    contentLength: 32768,
    contentRange: "bytes 0-32767/8450123",
  });
  assert(partialAudio && partialAudio.isAudio && partialAudio.ext === "mp3");
  assert.equal(partialAudio.size, 8450123);

  const unsizedRangeAudio = classifyMediaResponse({
    url: "https://cdn.music.example.com/live_chunk",
    statusCode: 206,
    contentType: "audio/mp4",
    contentLength: 16384,
    contentRange: "bytes 0-16383/*",
  });
  assert(unsizedRangeAudio && unsizedRangeAudio.isAudio && unsizedRangeAudio.ext === "m4a");

  const cdAudio = classifyMediaResponse({
    url: "https://cdn.podcast.example.com/play?id=55",
    filename: "episode-55.flac",
    statusCode: 200,
    contentType: "application/octet-stream",
    contentLength: 24000000,
  });
  assert(cdAudio && cdAudio.isAudio && cdAudio.ext === "flac");

  const oggAudio = classifyMediaResponse({
    url: "https://cdn.example.com/audio_stream",
    statusCode: 200,
    contentType: "application/ogg",
    contentLength: 120000,
  });
  assert(oggAudio && oggAudio.isAudio && oggAudio.ext === "ogg");

  const audioHls = classifyMediaResponse({
    url: "https://cdn.example.com/audio_playlist",
    statusCode: 200,
    contentType: "audio/mpegurl",
    contentLength: 920,
  });
  assert(audioHls && audioHls.isPlaylist && audioHls.isAudio && audioHls.ext === "m3u8");

  const shortVoice = classifyMediaResponse({
    url: "https://dict.example.com/pronounce/hello.mp3",
    statusCode: 200,
    contentType: "audio/mpeg",
    contentLength: 18432,
  });
  assert(shortVoice && shortVoice.isAudio);
  assert.equal(
    classifyMediaResponse({ url: "https://example.com/ui_beep.wav", statusCode: 200, contentType: "audio/wav", contentLength: 512 }),
    null
  );
});

test("Background state rehydrates tab media cleanly across MV3 worker restarts", async () => {
  const sessionStore = {
    opendm_tab_media_v1: {
      "42": [{ url: "https://cdn.example.com/stream.mp4", ext: "mp4", size: 9000000 }],
    },
  };
  const badgeUpdates = [];
  globalThis.chrome = {
    storage: {
      local: { get: async () => ({}), set: async () => {} },
      session: {
        get: async (keys) => {
          const out = {};
          for (const k of keys) if (k in sessionStore) out[k] = sessionStore[k];
          return out;
        },
        set: async (obj) => Object.assign(sessionStore, obj),
      },
    },
    action: {
      setBadgeText: async (v) => badgeUpdates.push(v),
      setBadgeBackgroundColor: async () => {},
    },
  };
  globalThis.browser = globalThis.chrome;

  const stateMod = await import(`../extension/src/background/state.js?rehydrate=${Date.now()}`);
  const media = await stateMod.getTabMedia(42);
  assert.equal(media.length, 1);
  assert.equal(media[0].url, "https://cdn.example.com/stream.mp4");

  await stateMod.recordTabMedia(42, { url: "https://cdn.example.com/audio.m4a", ext: "m4a", size: 2000000 });
  assert.equal(sessionStore.opendm_tab_media_v1["42"].length, 2);
  assert(badgeUpdates.some((b) => b.tabId === 42 && b.text === "2"));
});

test("YouTube playlist URL classification and protocol helpers behave accurately", () => {
  const purePl = "https://www.youtube.com/playlist?list=PLFgquLnL59alCl_2TQvOiD5Vgm1hCaGSI";
  const watchPl = "https://www.youtube.com/watch?v=dQw4w9WgXcQ&list=OLAK5uy_n9f7a8b9c";
  const mixUrl = "https://www.youtube.com/watch?v=dQw4w9WgXcQ&list=RDdQw4w9WgXcQ";
  const curatedAlbum = "https://music.youtube.com/playlist?list=RDCLAK5uy_kL34abc";
  const browseMusicPl = "https://music.youtube.com/browse/VLPLFgquLnL59alCl_2TQvOiD5Vgm1hCaGSI";
  const watchLater = "https://www.youtube.com/playlist?list=WL";

  assert.equal(extractYouTubePlaylistId(purePl), "PLFgquLnL59alCl_2TQvOiD5Vgm1hCaGSI");
  assert.equal(isYouTubePlaylistUrl(purePl), true);
  assert.equal(isYouTubePurePlaylistUrl(purePl), true);

  assert.equal(extractYouTubePlaylistId(browseMusicPl), "PLFgquLnL59alCl_2TQvOiD5Vgm1hCaGSI");
  assert.equal(isYouTubePlaylistUrl(browseMusicPl), true);
  assert.equal(isYouTubePurePlaylistUrl(browseMusicPl), true);

  assert.equal(extractYouTubePlaylistId(watchPl), "OLAK5uy_n9f7a8b9c");
  assert.equal(isYouTubePlaylistUrl(watchPl), true);
  assert.equal(isYouTubePurePlaylistUrl(watchPl), false);

  assert.equal(isYouTubeAlgorithmicMixId("RDdQw4w9WgXcQ"), true);
  assert.equal(isYouTubeAlgorithmicMixId("RDCLAK5uy_kL34abc"), false);
  assert.equal(isYouTubePlaylistUrl(mixUrl), false);
  assert.equal(isYouTubePlaylistUrl(curatedAlbum), true);

  assert.equal(isYouTubePrivateAccountListId("WL"), true);
  assert.equal(isYouTubePlaylistUrl(watchLater), false);

  const plMsg = buildPromptYouTubePlaylist("PLFgquLnL59alCl_2TQvOiD5Vgm1hCaGSI", watchPl, "Album");
  assert.equal(plMsg.action, "download");
  assert.equal(plMsg.url, purePl);
  assert.equal(plMsg.is_user_action, true);
  assert.equal(plMsg.prefer_single_video, false);

  const singleMsg = buildInterceptDownload({
    url: "https://www.youtube.com/watch?v=dQw4w9WgXcQ",
    isUserAction: true,
    preferSingleVideo: true,
  });
  assert.equal(singleMsg.prefer_single_video, true);
});

test("Popup UI exposes separate Video and Audio Only tabs for YouTube videos", () => {
  const html = fs.readFileSync(path.join(repoRoot, "extension/src/popup/popup.html"), "utf8");
  const css = fs.readFileSync(path.join(repoRoot, "extension/src/popup/popup.css"), "utf8");
  const js = fs.readFileSync(path.join(repoRoot, "extension/src/popup/popup.js"), "utf8");

  assert(html.includes('id="yt-tabs"'));
  assert(html.includes('id="tab-yt-video"'));
  assert(html.includes('id="tab-yt-audio"'));
  assert(html.includes('id="chk-skip-start-dialog"'));
  assert(css.includes(".yt-tabs"));
  assert(css.includes(".yt-tab.active"));
  assert(js.includes("sortVideoOptions"));
  assert(js.includes("sortAudioOptions"));
  assert(js.includes('activeYtTab === "audio"'));
  assert(js.includes("skipStartDialog"));
  assert.equal(DEFAULT_SETTINGS.skipStartDialog, false);

  const interceptMsg = buildInterceptDownload({
    url: "https://example.com/file.zip",
    noPrompt: true,
  });
  assert.equal(interceptMsg.no_prompt, true);
});

test("Background and popup handle native host errors without false connected state", () => {
  const bg = fs.readFileSync(path.join(repoRoot, "extension/src/background/index.js"), "utf8");
  const popup = fs.readFileSync(path.join(repoRoot, "extension/src/popup/popup.js"), "utf8");

  assert(bg.includes("formatNativeError"));
  assert(bg.includes("/unexpected error/i"));
  assert(popup.includes('res?.status === "ok"'));
  assert(!popup.includes("renderHostStatus({ connected: true, app_running: Boolean(res?.app_running) });\n  });"));
});

test("install_native_host.sh writes both legacy and XDG Firefox native messaging manifests", { skip: process.platform !== "linux" }, async (t) => {
  const { execFileSync } = await import("node:child_process");
  const tmpHome = fs.mkdtempSync(path.join(os.tmpdir(), "opendm-nmh-home-"));
  const tmpXdg = path.join(tmpHome, "xdg-cfg");
  const fakeHost = path.join(tmpHome, "opendm-native-host");
  t.after(() => fs.rmSync(tmpHome, { recursive: true, force: true }));

  fs.writeFileSync(fakeHost, "#!/bin/sh\nexit 0\n", { mode: 0o755 });
  execFileSync("bash", [path.join(repoRoot, "install_native_host.sh"), fakeHost], {
    env: { ...process.env, HOME: tmpHome, XDG_CONFIG_HOME: tmpXdg },
  });

  const legacyManifest = JSON.parse(
    fs.readFileSync(path.join(tmpHome, ".mozilla/native-messaging-hosts/com.opendm.host.json"), "utf8")
  );
  const xdgManifest = JSON.parse(
    fs.readFileSync(path.join(tmpXdg, "mozilla/native-messaging-hosts/com.opendm.host.json"), "utf8")
  );
  const dotConfigManifest = JSON.parse(
    fs.readFileSync(path.join(tmpHome, ".config/mozilla/native-messaging-hosts/com.opendm.host.json"), "utf8")
  );
  assert.equal(legacyManifest.path, fakeHost);
  assert.equal(xdgManifest.path, fakeHost);
  assert.equal(dotConfigManifest.path, fakeHost);
  assert.deepEqual(xdgManifest.allowed_extensions, ["extension@opendm.org"]);
});

test("Issue #10: signed GitHub redirect preservation, VTT subtitles, and streaming playlist classification", () => {
  // 1. Keep canonical GitHub release URL instead of ephemeral release-assets Azure SAS URL
  const ghReleaseUrl =
    "https://github.com/org/repo/releases/download/v9.3.10/Euro-Office-DesktopEditors-9.3.10-0-windows-x64.zip";
  const ghSasUrl =
    "https://release-assets.githubusercontent.com/github-production-release-asset/1078459577/96c7e8a4?sp=r&sv=2018-11-09&sr=b&spr=https&se=2026-12-20T07:19:56Z&sig=abc123&rscd=attachment;+filename=Euro-Office-DesktopEditors-9.3.10-0-windows-x64.zip";
  assert.equal(isExpiringSignedUrl(ghSasUrl), true);
  assert.equal(isExpiringSignedUrl(ghReleaseUrl), false);
  assert.equal(selectPreferredDownloadUrl(ghReleaseUrl, ghSasUrl), ghReleaseUrl);
  assert.equal(
    selectPreferredDownloadUrl("https://example.com/dl", "https://cdn.example.com/file.zip"),
    "https://cdn.example.com/file.zip"
  );

  // 2. Subtitle (.vtt / .srt / text/vtt) interception and media panel classification
  assert.equal(
    shouldInterceptDownload({
      url: "https://cdn.example.com/subs/vi.vtt",
      contentType: "text/plain",
      settings: DEFAULT_SETTINGS,
    }).intercept,
    true
  );
  const vttMedia = classifyMediaResponse({
    url: "https://cdn.example.com/subs/vi.vtt",
    contentType: "text/vtt",
    contentLength: 1024,
  });
  assert(vttMedia && vttMedia.isSubtitle === true && vttMedia.isAudio === false && vttMedia.ext === "vtt");

  const srtMedia = classifyMediaResponse({
    url: "https://cdn.example.com/subs/en.srt",
    contentType: "text/plain",
    contentLength: 512,
  });
  assert(srtMedia && srtMedia.isSubtitle === true && srtMedia.ext === "srt");

  // 3. HLS playlist served with text/plain or video/x-mpegurl
  const hlsText = classifyMediaResponse({
    url: "https://cdn.example.com/stream/master.m3u8",
    contentType: "text/plain",
  });
  assert(hlsText && hlsText.isPlaylist === true && hlsText.ext === "m3u8");
  assert.equal(
    shouldInterceptDownload({
      url: "https://cdn.example.com/stream/master.m3u8",
      contentType: "text/plain",
      settings: DEFAULT_SETTINGS,
    }).intercept,
    false
  );
});

test("Report features: header allow-list, Meta efg/range cleanup, magic-byte sniffing, and site scrapers", async () => {
  // 1. Header allow-list keeps Origin/Referer/Authorization/X-*/Sec-Fetch-* and drops Host
  const filtered = filterCapturedHeaders([
    { name: "Origin", value: "https://player.example.com" },
    { name: "Referer", value: "https://player.example.com/embed/1" },
    { name: "Authorization", value: "Bearer abc" },
    { name: "X-Custom-Token", value: "xyz" },
    { name: "Sec-Fetch-Mode", value: "cors" },
    { name: "Host", value: "cdn.example.com" },
  ]);
  assert.equal(filtered.Origin, "https://player.example.com");
  assert.equal(filtered.Authorization, "Bearer abc");
  assert.equal(filtered["X-Custom-Token"], "xyz");
  assert.equal(filtered["Sec-Fetch-Mode"], "cors");
  assert.equal(filtered.Host, undefined);

  // 2. Meta fbcdn efg decoder + bytestart/byteend stripping
  const efgB64 = Buffer.from(
    JSON.stringify({ vencode_tag: "dash_vp9-basic-gen2_1080p", bitrate: 2400000, duration_s: 65 })
  ).toString("base64url");
  const fbUrl = `https://video.fxxx.fbcdn.net/v/t42.1790-2/sample.mp4?efg=${efgB64}&bytestart=0&byteend=99999`;
  const efg = decodeMetaEfgParam(fbUrl);
  assert(efg && efg.quality === "1080p" && efg.duration === 65 && efg.isAudioOnly === false);
  const cleanedFbUrl = stripByteRangeParams(fbUrl);
  assert(!cleanedFbUrl.includes("bytestart=") && !cleanedFbUrl.includes("byteend="));
  const classifiedFb = classifyMediaResponse({ url: fbUrl, contentType: "video/mp4", contentLength: 500000 });
  assert(classifiedFb && classifiedFb.quality === "1080p" && !classifiedFb.url.includes("bytestart="));

  // 3. Magic-byte sniffing for extension-less HLS / DASH / VTT / SRT
  assert.equal(sniffManifestSignature("#EXTM3U\n#EXT-X-TARGETDURATION:6\n")?.streamType, "hls");
  assert.equal(
    sniffManifestSignature('<?xml version="1.0"?><MPD xmlns="urn:mpeg:dash:schema:mpd:2011"><Period/></MPD>')?.streamType,
    "dash"
  );
  assert.equal(sniffManifestSignature("WEBVTT\n\n00:00:01.000 --> 00:00:03.000\nHello")?.streamType, "subtitle");
  assert.equal(
    sniffManifestSignature("1\n00:00:01,000 --> 00:00:03,000\nHello\n")?.ext,
    "srt"
  );
  assert.equal(
    shouldProbeManifestSignature({ url: "https://cdn.example.com/hls/abc123", contentType: "text/plain" }),
    true
  );
  assert.equal(
    shouldProbeManifestSignature({ url: "https://cdn.example.com/app.js", contentType: "application/javascript" }),
    false
  );

  // 4. Native messaging protocol forwards custom headers map
  const msg = buildInterceptDownload({
    url: "https://cdn.example.com/master.m3u8",
    headers: { Origin: "https://site.example.com", "X-Token": "123" },
  });
  assert.equal(msg.headers.Origin, "https://site.example.com");
  assert.equal(msg.headers["X-Token"], "123");

  // 5. Verify Meta scraper and site extractors exist & parse embedded payloads cleanly
  const vm = await import("node:vm");
  const loadContentScript = (relPath, href, hostname) => {
    const mod = { exports: {} };
    const ctx = {
      module: mod,
      exports: mod.exports,
      URL,
      setTimeout: () => ({ unref: () => {} }),
      setInterval: () => ({ unref: () => {} }),
      document: {
        title: "Test Clip",
        addEventListener: () => {},
        querySelectorAll: () => [],
        getElementById: () => null,
      },
      window: { location: { href, hostname }, addEventListener: () => {} },
    };
    ctx.globalThis = ctx;
    vm.runInNewContext(fs.readFileSync(path.join(repoRoot, relPath), "utf8"), ctx);
    return mod.exports;
  };

  const metaMod = loadContentScript(
    "extension/src/content/meta_scraper.js",
    "https://www.facebook.com/watch/?v=123",
    "www.facebook.com"
  );
  const metaHtml =
    '<script type="application/json">{"data":{"playable_url_quality_hd":"https:\\/\\/video.fxxx.fbcdn.net\\/v\\/hd.mp4?bytestart=0&byteend=100","hls_playlist_url":"https:\\/\\/video.fxxx.fbcdn.net\\/v\\/master.m3u8"}}</script>';
  const metaItems = metaMod.extractFromHtmlText(metaHtml);
  assert(metaItems.some((i) => i.url === "https://video.fxxx.fbcdn.net/v/hd.mp4" && i.quality === "HD"));
  assert(metaItems.some((i) => i.streamType === "hls" && i.ext === "m3u8"));

  const extMod = loadContentScript(
    "extension/src/content/site_extractors.js",
    "https://www.tiktok.com/@u/video/1",
    "www.tiktok.com"
  );
  const ttItems = extMod.extractTikTokItems({
    __DEFAULT_SCOPE__: {
      "webapp.video-detail": {
        itemInfo: {
          itemStruct: {
            desc: "Sample TT",
            video: {
              bitrateInfo: [
                { GearName: "1080p", PlayAddr: { Height: 1080, UrlList: ["https://v16.tiktokcdn.com/video/1080.mp4"] } },
              ],
            },
          },
        },
      },
    },
  });
  assert(ttItems.length === 1 && ttItems[0].quality === "1080p");
});

const assert = require("assert");
const fs = require("fs");
const path = require("path");

console.log("Running OpenDM Universal Media Hover Panel Tests...");

// Guard: enforce zero innerHTML across extension/src
function walkFiles(dir) {
  let results = [];
  for (const entry of fs.readdirSync(dir, { withFileTypes: true })) {
    const abs = path.join(dir, entry.name);
    if (entry.isDirectory()) results = results.concat(walkFiles(abs));
    else if (entry.name.endsWith(".js")) results.push(abs);
  }
  return results;
}

for (const jsFile of walkFiles(path.join(__dirname, "../extension/src"))) {
  const src = fs.readFileSync(jsFile, "utf8");
  assert(!src.includes("innerHTML"), `Disallowed innerHTML found in ${jsFile}`);
}
console.log("[PASS] Zero innerHTML policy verified across extension/src");

// Mock DOM environment
const listeners = {};
class MockNode {
  constructor(tag) {
    this.tagName = (tag || "DIV").toUpperCase();
    this.id = "";
    this.className = "";
    this.textContent = "";
    this.style = { display: "", top: "", left: "", right: "" };
    this.children = [];
    this.parentNode = null;
    this.attributes = {};
    this._listeners = {};
    this._rect = { top: 0, bottom: 0, left: 0, right: 0, width: 0, height: 0 };
  }
  appendChild(child) {
    if (child.parentNode) {
      const idx = child.parentNode.children.indexOf(child);
      if (idx >= 0) child.parentNode.children.splice(idx, 1);
    }
    child.parentNode = this;
    this.children.push(child);
    return child;
  }
  removeChild(child) {
    const idx = this.children.indexOf(child);
    if (idx >= 0) {
      this.children.splice(idx, 1);
      child.parentNode = null;
    }
    return child;
  }
  get firstChild() {
    return this.children[0] || null;
  }
  get lastChild() {
    return this.children[this.children.length - 1] || null;
  }
  setAttribute(k, v) {
    this.attributes[k] = v;
  }
  addEventListener(ev, fn) {
    this._listeners[ev] = this._listeners[ev] || [];
    this._listeners[ev].push(fn);
  }
  dispatch(ev, eventObj = {}) {
    (this._listeners[ev] || []).forEach((fn) => fn(eventObj));
  }
  attachShadow() {
    this.shadowRoot = new MockNode("SHADOW-ROOT");
    return this.shadowRoot;
  }
  getBoundingClientRect() {
    return this._rect;
  }
  querySelectorAll(sel) {
    const tags = sel.split(",").map((s) => s.trim().toLowerCase());
    const out = [];
    const walk = (node) => {
      for (const c of node.children) {
        if (c.tagName && tags.includes(c.tagName.toLowerCase())) out.push(c);
        walk(c);
      }
    };
    walk(this);
    return out;
  }
}

const mockDoc = {
  title: "Sample Page",
  fullscreenElement: null,
  documentElement: new MockNode("HTML"),
  body: new MockNode("BODY"),
  createElement: (tag) => new MockNode(tag),
  querySelectorAll: (sel) => mockDoc.body.querySelectorAll(sel),
  elementsFromPoint: () => [],
  addEventListener: (ev, fn) => {
    listeners[ev] = listeners[ev] || [];
    listeners[ev].push(fn);
  },
  dispatch(ev, obj = {}) {
    (listeners[ev] || []).forEach((fn) => fn(obj));
  },
};
mockDoc.documentElement.appendChild(mockDoc.body);

const mockWin = {
  innerWidth: 1920,
  innerHeight: 1080,
  location: { href: "https://twitter.com/user/status/123", hostname: "twitter.com" },
};

const sentMessages = [];
let mockMedia = [
  { url: "https://video.twimg.com/ext_tw_video/test_1080.mp4", ext: "mp4", size: 15420000 },
  { url: "https://video.twimg.com/ext_tw_video/test_720.mp4", ext: "mp4", size: 8200000 },
];
let mockYtOptions = [
  {
    label: "720p (MP4) [Video + 128k Audio] - 24 MB",
    quality: "720p",
    fps: 30,
    container: "mp4",
    video_url: "https://rr1.googlevideo.com/videoplayback?itag=136",
    audio_url: "https://rr1.googlevideo.com/videoplayback?itag=140",
    user_agent: "com.google.android.apps.youtube.vr.oculus/1.60.19",
    size: 24000000,
    size_str: "24 MB",
    is_audio: false,
    is_muxed: true,
  },
  {
    label: "1080p (MP4) [Video + 128k Audio] - 42 MB",
    quality: "1080p",
    fps: 60,
    container: "mp4",
    video_url: "https://rr1.googlevideo.com/videoplayback?itag=137",
    audio_url: "https://rr1.googlevideo.com/videoplayback?itag=140",
    user_agent: "com.google.android.apps.youtube.vr.oculus/1.60.19",
    size: 42000000,
    size_str: "42 MB",
    is_audio: false,
    is_muxed: true,
  },
  {
    label: "Audio Only - WEBM (64 kbps) - 1.9 MB",
    quality: "64 kbps",
    container: "WEBM",
    url: "https://rr1.googlevideo.com/videoplayback?itag=249&mime=audio%2Fwebm",
    user_agent: "com.google.android.apps.youtube.vr.oculus/1.60.19",
    size: 1900000,
    size_str: "1.9 MB",
    is_audio: true,
    is_muxed: false,
  },
  {
    label: "Audio Only - M4A (128 kbps) - 3.8 MB",
    quality: "128 kbps",
    container: "M4A",
    url: "https://rr1.googlevideo.com/videoplayback?itag=140&mime=audio%2Fmp4",
    user_agent: "com.google.android.apps.youtube.vr.oculus/1.60.19",
    size: 3800000,
    size_str: "3.8 MB",
    is_audio: true,
    is_muxed: false,
  },
];

const runtimeListeners = [];
const mockExt = {
  runtime: {
    getURL: (p) => "chrome-extension://ekehfpkieofbbgakjbmefknbbabjpoog/" + p,
    sendMessage: (msg, cb) => {
      sentMessages.push(msg);
      let resp = { status: "ok" };
      if (msg.type === "OPENDM_GET_PANEL_DATA") {
        resp = { enabled: true, captureMedia: true, siteDisabled: false, media: mockMedia };
      } else if (msg.type === "OPENDM_EXTRACT_YOUTUBE") {
        resp = { status: "ok", title: "Big Buck Bunny", options: mockYtOptions };
      }
      if (cb) cb(resp);
      return Promise.resolve(resp);
    },
    onMessage: { addListener: (fn) => runtimeListeners.push(fn) },
  },
};

global.window = mockWin;
global.document = mockDoc;
global.location = mockWin.location;
global.browser = mockExt;
global.chrome = mockExt;

const panelPath = path.join(__dirname, "../extension/src/content/media_panel.js");
eval(fs.readFileSync(panelPath, "utf8"));

assert.strictEqual(global.__opendmMediaPanelInitialized, true, "Panel must initialize");
const host = mockDoc.body.children.find((c) => c.id === "__opendm_media_panel_host__");
assert(host && host.shadowRoot, "Host container with Shadow DOM must exist");
const panel = host.shadowRoot.children.find((c) => c.id === "opendm-panel");
const bar = panel.children.find((c) => c.id === "opendm-bar");
const menu = panel.children.find((c) => c.id === "opendm-menu");
assert(panel && bar && menu, "Panel, bar, and menu must be present inside Shadow DOM");

// Tier 1: Shadow DOM <shreddit-player> composedPath detection
const redditPlayer = new MockNode("SHREDDIT-PLAYER");
const redditShadow = redditPlayer.attachShadow();
const redditVideo = new MockNode("VIDEO");
redditVideo.currentSrc = "blob:https://www.reddit.com/video1";
redditVideo._rect = { top: 60, bottom: 460, left: 100, right: 900, width: 800, height: 400 };
redditShadow.appendChild(redditVideo);
mockDoc.body.appendChild(redditPlayer);

mockDoc.dispatch("mousemove", {
  clientX: 300,
  clientY: 200,
  composedPath: () => [redditVideo, redditShadow, redditPlayer, mockDoc.body],
});
assert.strictEqual(panel.style.display, "block", "Tier 1 Shadow DOM video must show panel");
assert.strictEqual(panel.style.top, "68px", "Panel top must align to video top + 8px");
console.log("[PASS] Tier 1 Shadow DOM video detection verified");

// Tier 2: elementsFromPoint piercing click shield overlay
const shield = new MockNode("DIV");
const twVideo = new MockNode("VIDEO");
twVideo.currentSrc = "https://video.twimg.com/direct.mp4";
twVideo._rect = { top: 120, bottom: 520, left: 200, right: 920, width: 720, height: 400 };
mockDoc.body.appendChild(twVideo);
mockDoc.body.appendChild(shield);
mockDoc.elementsFromPoint = () => [shield, twVideo, mockDoc.body];

setTimeout(() => {
  mockDoc.dispatch("mousemove", {
    clientX: 400,
    clientY: 250,
    composedPath: () => [shield, mockDoc.body],
  });
  assert.strictEqual(panel.style.display, "block", "Tier 2 overlay piercing must show panel");

  // Click bar to populate dropdown menu with captured streams + HTML5 fallback
  bar.dispatch("click", { stopPropagation: () => {} });
  assert.strictEqual(menu.style.display, "block", "Menu must open on bar click");
  assert(menu.children.length >= 2, "Menu must list sniffed stream options");
  menu.children[0].dispatch("click", { stopPropagation: () => {} });
  const dlMsg = sentMessages.find((m) => m.type === "OPENDM_DOWNLOAD");
  assert(dlMsg && dlMsg.url.includes("test_1080.mp4"), "Clicking stream item must emit OPENDM_DOWNLOAD");
  console.log("[PASS] Stream menu rendering and download dispatch verified");

  // Fullscreen reparenting test
  const fsBox = new MockNode("DIV");
  mockDoc.fullscreenElement = fsBox;
  mockDoc.dispatch("fullscreenchange", {});
  assert.strictEqual(host.parentNode, fsBox, "Host must reparent into fullscreenElement");
  mockDoc.fullscreenElement = null;
  mockDoc.dispatch("fullscreenchange", {});
  assert.strictEqual(host.parentNode, mockDoc.body, "Host must return to document.body after exiting fullscreen");
  console.log("[PASS] Fullscreen reparenting verified");

  // YouTube extract_youtube quality menu + canonical watch + playlist trigger test
  mockWin.location.hostname = "www.youtube.com";
  mockWin.location.href = "https://www.youtube.com/watch?v=dQw4w9WgXcQ&list=PLTestPlaylist123";
  mockDoc.title = "Rick Astley - YouTube";
  menu.style.display = "none";
  bar.dispatch("click", { stopPropagation: () => {} });

  setTimeout(() => {
    const ytReq = sentMessages.find((m) => m.type === "OPENDM_EXTRACT_YOUTUBE");
    assert(ytReq && ytReq.url.includes("watch?v=dQw4w9WgXcQ"), "YouTube bar click must invoke OPENDM_EXTRACT_YOUTUBE");

    const collectText = (node) => {
      let s = node.textContent || "";
      for (const c of node.children || []) s += " " + collectText(c);
      return s.trim();
    };

    const tabsBar = menu.children.find((c) => c.className === "opendm-yt-tabs");
    const listBox = menu.children.find((c) => c.className === "opendm-yt-list");
    const footerBox = menu.children.find((c) => c.className === "opendm-menu-footer");
    assert(tabsBar && listBox && footerBox, "YouTube menu must contain tabs, format list, and footer sections");

    const videoTabBtn = tabsBar.children.find((c) => c.attributes["data-yt-tab"] === "video");
    const audioTabBtn = tabsBar.children.find((c) => c.attributes["data-yt-tab"] === "audio");
    assert(videoTabBtn && audioTabBtn, "YouTube menu must provide separate Video and Audio Only tabs");
    assert(videoTabBtn.className.includes("active"), "Video tab must be active by default on YouTube watch pages");
    assert.strictEqual(listBox.children.length, 2, "Video tab must show only the 2 video formats");
    assert(collectText(listBox.children[0]).includes("1080p"), "Highest resolution (1080p) must be sorted first in Video tab");
    assert(!listBox.children.some((c) => collectText(c).includes("128 kbps")), "Video tab must not mix Audio Only items");

    // Switch to Audio Only tab and verify only audio formats render (highest bitrate first)
    audioTabBtn.dispatch("click", { stopPropagation: () => {} });
    const updatedTabs = menu.children.find((c) => c.className === "opendm-yt-tabs");
    const updatedList = menu.children.find((c) => c.className === "opendm-yt-list");
    const activeAudioTab = updatedTabs.children.find((c) => c.attributes["data-yt-tab"] === "audio");
    assert(activeAudioTab.className.includes("active"), "Clicking Audio Only tab must activate it");
    assert.strictEqual(updatedList.children.length, 2, "Audio Only tab must show only the 2 audio formats");
    assert(collectText(updatedList.children[0]).includes("128 kbps"), "Highest audio bitrate must be sorted first in Audio Only tab");
    assert(!updatedList.children.some((c) => collectText(c).includes("1080p")), "Audio Only tab must not mix Video items");

    // Switch back to Video tab and test format + footer actions
    updatedTabs.children.find((c) => c.attributes["data-yt-tab"] === "video").dispatch("click", { stopPropagation: () => {} });
    const videoListAgain = menu.children.find((c) => c.className === "opendm-yt-list");
    const footerNow = menu.children.find((c) => c.className === "opendm-menu-footer");

    const plBtn = footerNow.children.find((c) => collectText(c).includes("Open Playlist in OpenDM"));
    assert(plBtn, "YouTube footer must include playlist trigger when list= present");
    plBtn.dispatch("click", { stopPropagation: () => {} });
    const plDl = sentMessages.filter((m) => m.type === "OPENDM_DOWNLOAD").pop();
    assert(plDl && plDl.url === "https://www.youtube.com/playlist?list=PLTestPlaylist123" && plDl.preferSingleVideo === false,
      "Clicking playlist item must send canonical playlist URL with preferSingleVideo=false");

    const directBtn = footerNow.children.find((c) => collectText(c).includes("Open video in OpenDM"));
    assert(directBtn, "YouTube footer must include direct fallback");
    directBtn.dispatch("click", { stopPropagation: () => {} });
    const directDl = sentMessages.filter((m) => m.type === "OPENDM_DOWNLOAD").pop();
    assert(directDl && directDl.url === "https://www.youtube.com/watch?v=dQw4w9WgXcQ" && directDl.preferSingleVideo === true,
      "Direct fallback must canonicalize to single watch URL with preferSingleVideo=true");

    videoListAgain.children[0].dispatch("click", { stopPropagation: () => {} });
    const ytDl = sentMessages.filter((m) => m.type === "OPENDM_DOWNLOAD").pop();
    assert(ytDl && ytDl.audioUrl && ytDl.audioUrl.includes("itag=140"), "Muxed YT option must pass clean separate audioUrl");
    assert(ytDl.userAgent && ytDl.userAgent.includes("youtube.vr"), "YT option must preserve extracted InnerTube userAgent");
    console.log("[PASS] YouTube Video & Audio Only tabs, sorting, dual-stream & playlist dispatch verified");

    // YouTube Music automatic audio panel & Audio Only tab default test
    mockWin.location.hostname = "music.youtube.com";
    mockWin.location.href = "https://music.youtube.com/watch?v=abcDEF98765";
    mockDoc.title = "Synthwave Track - YouTube Music";
    mockDoc.dispatch("yt-navigate-finish", {});

    setTimeout(() => {
      const labelNode = bar.children.find((c) => c.className === "opendm-label");
      assert.strictEqual(panel.style.display, "block", "YouTube Music watch page must auto-show audio panel");
      assert.strictEqual(labelNode.textContent, "Download this audio", "YouTube Music panel must display 'Download this audio'");
      menu.style.display = "none";
      bar.dispatch("click", { stopPropagation: () => {} });
      const ytmTabs = menu.children.find((c) => c.className === "opendm-yt-tabs");
      const ytmList = menu.children.find((c) => c.className === "opendm-yt-list");
      const ytmAudioTab = ytmTabs.children.find((c) => c.attributes["data-yt-tab"] === "audio");
      assert(ytmAudioTab.className.includes("active"), "YouTube Music dropdown must default to Audio Only tab");
      assert(
        collectText(ytmList.children[0]).includes("128 kbps") && collectText(ytmList.children[0]).includes("M4A"),
        "YouTube Music Audio Only tab must rank best M4A format first"
      );
      ytmList.children[0].dispatch("click", { stopPropagation: () => {} });
      const ytmDl = sentMessages.filter((m) => m.type === "OPENDM_DOWNLOAD").pop();
      assert(ytmDl && ytmDl.filename.endsWith(".m4a"), "YouTube Music audio download must use lowercase .m4a filename");
      console.log("[PASS] YouTube Music automatic audio panel & Audio Only tab verified");

      // Non-YouTube compact <audio controls> hover (< 80px height) & page-level docked audio stream test
      mockWin.location.hostname = "soundcloud.example.com";
      mockWin.location.href = "https://soundcloud.example.com/artist/track";
      mockDoc.title = "Indie Song";
      mockMedia = [
        {
          url: "https://cf-media.sndcdn.com/track_128k.mp3",
          ext: "mp3",
          contentType: "audio/mpeg",
          size: 6291456,
          isAudio: true,
          filename: "Indie Song.mp3",
        },
      ];
      runtimeListeners.forEach((fn) => fn({ type: "OPENDM_MEDIA_UPDATE", media: mockMedia }));
      assert.strictEqual(panel.style.display, "block", "Sniffed audio stream must auto-show docked audio panel on webpage");
      assert.strictEqual(labelNode.textContent, "Download this audio", "Docked audio panel must say 'Download this audio'");

      // Dismiss button hides current track, and new audio track re-shows panel
      const closeNode = bar.children.find((c) => c.className === "opendm-close");
      closeNode.dispatch("click", { stopPropagation: () => {} });
      assert.strictEqual(panel.style.display, "none", "Clicking dismiss must hide docked audio panel");

      mockMedia = [
        ...mockMedia,
        {
          url: "https://cf-media.sndcdn.com/track_next.mp3",
          ext: "mp3",
          contentType: "audio/mpeg",
          size: 5100000,
          isAudio: true,
          filename: "Next Song.mp3",
        },
      ];
      runtimeListeners.forEach((fn) => fn({ type: "OPENDM_MEDIA_UPDATE", media: mockMedia }));
      assert.strictEqual(panel.style.display, "block", "New audio stream must re-surface docked audio panel");

      // Hovering a compact 42px-tall <audio controls> element positions bar above controls
      const htmlAudio = new MockNode("AUDIO");
      const audioSrc = new MockNode("SOURCE");
      audioSrc.src = "https://cdn.example.com/podcast_ep1.mp3";
      audioSrc.type = "audio/mpeg";
      htmlAudio.appendChild(audioSrc);
      htmlAudio._rect = { top: 200, bottom: 242, left: 120, right: 420, width: 300, height: 42 };
      mockDoc.body.appendChild(htmlAudio);

      setTimeout(() => {
        mockDoc.dispatch("mousemove", {
          clientX: 250,
          clientY: 220,
          composedPath: () => [htmlAudio, mockDoc.body],
        });
        assert.strictEqual(panel.style.display, "block", "Compact 42px <audio> element must trigger hover panel");
        assert.strictEqual(panel.style.top, "166px", "Compact <audio> hover panel must position above controls (top - 34)");
        assert.strictEqual(labelNode.textContent, "Download this audio", "Hovered <audio> must display 'Download this audio'");
        menu.style.display = "none";
        bar.dispatch("click", { stopPropagation: () => {} });
        const menuLabels = menu.children.map((c) => c.children[0]?.textContent || "");
        assert(menuLabels.some((l) => l.includes("podcast_ep1.mp3")), "Menu must include <audio><source> MP3 track");
        console.log("[PASS] Compact <audio> hover & docked webpage audio panel verified");

        // Issue #10: Facebook-style late overlay stacking, pointerdown stopPropagation & VTT <track> subtitle detection
        const fbOverlay = new MockNode("DIV");
        mockDoc.body.appendChild(fbOverlay);
        const fbVideo = new MockNode("VIDEO");
        fbVideo.currentSrc = "https://video.fbcdn.net/v/sample.mp4";
        fbVideo._rect = { top: 100, bottom: 500, left: 100, right: 800, width: 700, height: 400 };
        const vttTrack = new MockNode("TRACK");
        vttTrack.src = "https://cdn.example.com/subs/vietsub.vtt";
        vttTrack.setAttribute("srclang", "vi");
        vttTrack.setAttribute("label", "Vietnamese");
        fbVideo.appendChild(vttTrack);
        mockDoc.body.appendChild(fbVideo);

        let stoppedPointer = false;
        panel.dispatch("pointerdown", { stopPropagation: () => { stoppedPointer = true; } });
        assert.strictEqual(stoppedPointer, true, "panel must stop pointerdown propagation to host page");

        setTimeout(() => {
          menu.style.display = "none";
          mockDoc.dispatch("mousemove", {
            clientX: 300,
            clientY: 250,
            composedPath: () => [fbVideo, mockDoc.body],
          });
          assert.strictEqual(
            mockDoc.body.children[mockDoc.body.children.length - 1],
            host,
            "Host must be moved to end of body so it stays clickable above late Facebook overlays"
          );
          bar.dispatch("click", { stopPropagation: () => {} });
          const fbMenuLabels = menu.children.map((c) => c.children[0]?.textContent || "");
          assert(
            fbMenuLabels.some((l) => l.includes("vietsub.vtt")),
            "Menu must list <track> .vtt subtitle files"
          );
          console.log("[PASS] Facebook overlay stacking, pointer isolation & VTT <track> subtitles verified");
          console.log("All OpenDM Media Hover Panel tests passed!");
        }, 75);
      }, 75);
    }, 30);
  }, 20);
}, 75);

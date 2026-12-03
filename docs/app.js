(() => {
  const liveStatus = document.getElementById("live-status");
  const announce = (msg) => {
    if (liveStatus) liveStatus.textContent = msg;
  };

  // Accessible platform screenshot tabs (click + Left/Right keyboard navigation)
  const tabBtns = Array.from(document.querySelectorAll(".tab-btn"));
  const winGallery = document.getElementById("gallery-win32");
  const linuxGallery = document.getElementById("gallery-linux");

  function selectPlatform(targetBtn) {
    const target = targetBtn.getAttribute("data-platform");
    for (const b of tabBtns) {
      const active = b === targetBtn;
      b.classList.toggle("active", active);
      b.setAttribute("aria-selected", active ? "true" : "false");
    }
    if (winGallery && linuxGallery) {
      winGallery.classList.toggle("hidden", target !== "win32");
      linuxGallery.classList.toggle("hidden", target !== "linux");
    }
  }

  tabBtns.forEach((btn, idx) => {
    btn.addEventListener("click", () => selectPlatform(btn));
    btn.addEventListener("keydown", (ev) => {
      if (ev.key === "ArrowRight" || ev.key === "ArrowLeft") {
        ev.preventDefault();
        const nextIdx =
          ev.key === "ArrowRight"
            ? (idx + 1) % tabBtns.length
            : (idx - 1 + tabBtns.length) % tabBtns.length;
        tabBtns[nextIdx].focus();
        selectPlatform(tabBtns[nextIdx]);
      }
    });
  });

  // Copy-to-clipboard buttons for CLI snippets
  for (const copyBtn of document.querySelectorAll(".copy-btn")) {
    copyBtn.addEventListener("click", async () => {
      const text = copyBtn.getAttribute("data-copy") || "";
      if (!text || !navigator.clipboard?.writeText) return;
      try {
        await navigator.clipboard.writeText(text);
        const orig = copyBtn.textContent;
        copyBtn.textContent = "Copied";
        announce(`Copied command: ${text}`);
        setTimeout(() => {
          copyBtn.textContent = orig;
        }, 1600);
      } catch {
        // Ignore clipboard permission errors
      }
    });
  }

  // Accessible screenshot lightbox with Escape + focus return
  const lightbox = document.getElementById("lightbox");
  const lightboxImg = document.getElementById("lightbox-img");
  const lightboxCap = document.getElementById("lightbox-caption");
  const lightboxClose = document.getElementById("lightbox-close");
  let lastTrigger = null;

  function openLightbox(trigger) {
    if (!lightbox || !lightboxImg || !lightboxCap) return;
    lastTrigger = trigger;
    lightboxImg.src = trigger.getAttribute("data-src") || "";
    lightboxImg.alt = trigger.querySelector("img")?.alt || "";
    lightboxCap.textContent = trigger.getAttribute("data-caption") || "";
    lightbox.classList.remove("hidden");
    lightboxClose?.focus();
  }

  function closeLightbox() {
    if (!lightbox || lightbox.classList.contains("hidden")) return;
    lightbox.classList.add("hidden");
    if (lightboxImg) lightboxImg.src = "";
    lastTrigger?.focus?.();
    lastTrigger = null;
  }

  for (const zoomBtn of document.querySelectorAll(".img-zoom-btn")) {
    zoomBtn.addEventListener("click", () => openLightbox(zoomBtn));
  }

  lightboxClose?.addEventListener("click", closeLightbox);
  for (const backdrop of document.querySelectorAll("[data-close-lightbox]")) {
    backdrop.addEventListener("click", closeLightbox);
  }
  document.addEventListener("keydown", (ev) => {
    if (ev.key === "Escape") closeLightbox();
  });

  // Progressive enhancement: resolve direct asset download links from latest GitHub Release
  fetch("https://api.github.com/repos/nadermkhan/opendm/releases/latest", {
    headers: { Accept: "application/vnd.github+json" },
  })
    .then((r) => (r.ok ? r.json() : null))
    .then((rel) => {
      if (!rel || !Array.isArray(rel.assets)) return;
      const meta = document.getElementById("release-meta");
      if (meta && rel.tag_name) {
        meta.textContent = `Latest release: ${rel.tag_name} • Windows 10/11 (x64) & Linux (amd64 .deb / .tar.gz)`;
      }
      const winAsset = rel.assets.find((a) => /Windows.*\.zip$/i.test(a.name || ""));
      const debAsset = rel.assets.find((a) => /\.deb$/i.test(a.name || ""));
      const winBtn = document.getElementById("dl-win");
      const linuxBtn = document.getElementById("dl-linux");
      if (winAsset?.browser_download_url && winBtn) {
        winBtn.href = winAsset.browser_download_url;
      }
      if (debAsset?.browser_download_url && linuxBtn) {
        linuxBtn.href = debAsset.browser_download_url;
        linuxBtn.textContent = `Download ${debAsset.name}`;
      }
    })
    .catch(() => {
      // Keep fallback links to releases/latest
    });
})();

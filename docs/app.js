(() => {
  const liveStatus = document.getElementById("live-status");
  const announce = (msg) => {
    if (liveStatus) liveStatus.textContent = msg;
  };

  // Platform tabs (click + ArrowLeft/ArrowRight keyboard support)
  const tabBtns = Array.from(document.querySelectorAll(".tab"));
  const winPanel = document.getElementById("panel-win32");
  const linuxPanel = document.getElementById("panel-linux");

  function selectPlatform(targetBtn) {
    const target = targetBtn.getAttribute("data-platform");
    for (const b of tabBtns) {
      const active = b === targetBtn;
      b.classList.toggle("active", active);
      b.setAttribute("aria-selected", active ? "true" : "false");
    }
    if (winPanel && linuxPanel) {
      winPanel.classList.toggle("hidden", target !== "win32");
      linuxPanel.classList.toggle("hidden", target !== "linux");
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

  // CLI copy buttons with feedback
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
        }, 1500);
      } catch {
        copyBtn.textContent = "Failed";
      }
    });
  }

  // Lightbox preview with Escape + focus restore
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

  for (const btn of document.querySelectorAll(".zoom-trigger")) {
    btn.addEventListener("click", () => openLightbox(btn));
  }
  lightboxClose?.addEventListener("click", closeLightbox);
  for (const scrim of document.querySelectorAll("[data-close-lightbox]")) {
    scrim.addEventListener("click", closeLightbox);
  }
  document.addEventListener("keydown", (ev) => {
    if (ev.key === "Escape") closeLightbox();
  });

  // Release state (loading -> ready or explicit fallback)
  const releaseStatus = document.getElementById("release-status");
  const statusText = releaseStatus?.querySelector(".status-text");

  fetch("https://api.github.com/repos/nadermkhan/opendm/releases/latest", {
    headers: { Accept: "application/vnd.github+json" },
  })
    .then((r) => (r.ok ? r.json() : null))
    .then((rel) => {
      if (!rel || !Array.isArray(rel.assets)) {
        throw new Error("No release payload");
      }
      if (releaseStatus && statusText) {
        releaseStatus.classList.remove("is-loading");
        releaseStatus.classList.add("is-ready");
        const tag = rel.tag_name || "latest";
        const dateStr = rel.published_at ? rel.published_at.slice(0, 10) : "";
        statusText.textContent = dateStr
          ? `Latest build ${tag} (${dateStr}) — Windows x64 ZIP & Linux .deb ready`
          : `Latest build ${tag} — Windows x64 ZIP & Linux .deb ready`;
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
      if (releaseStatus && statusText) {
        releaseStatus.classList.remove("is-loading");
        releaseStatus.classList.add("is-fallback");
        statusText.textContent = "Windows x64 Portable ZIP & Linux amd64 (.deb / .tar.gz) via GitHub Releases";
      }
    });
})();

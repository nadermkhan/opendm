(() => {
  const tabBtns = document.querySelectorAll(".tab-btn");
  const winGallery = document.getElementById("gallery-win32");
  const linuxGallery = document.getElementById("gallery-linux");

  for (const btn of tabBtns) {
    btn.addEventListener("click", () => {
      const target = btn.getAttribute("data-platform");
      for (const b of tabBtns) {
        const active = b === btn;
        b.classList.toggle("active", active);
        b.setAttribute("aria-selected", active ? "true" : "false");
      }
      if (winGallery && linuxGallery) {
        winGallery.classList.toggle("hidden", target !== "win32");
        linuxGallery.classList.toggle("hidden", target !== "linux");
      }
    });
  }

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

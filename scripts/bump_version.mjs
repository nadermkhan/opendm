#!/usr/bin/env node
/**
 * Zero-dependency version sync & verification utility for OpenDM.
 *
 * Usage:
 *   node scripts/bump_version.mjs --check          # Verify all files match VERSION
 *   node scripts/bump_version.mjs <x.y.z>          # Update VERSION and all synced files
 *   node scripts/bump_version.mjs --check-tag <vX> # Also verify git tag matches VERSION
 */

import fs from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const repoRoot = path.resolve(__dirname, "..");

const SEMVER_RE = /^\d+\.\d+\.\d+(?:-[0-9A-Za-z.-]+)?$/;

function readText(rel) {
  return fs.readFileSync(path.join(repoRoot, rel), "utf8");
}

function writeText(rel, content) {
  fs.writeFileSync(path.join(repoRoot, rel), content, "utf8");
}

function baseSemver(ver) {
  return ver.split("-")[0];
}

function todayIso() {
  return new Date().toISOString().slice(0, 10);
}

const args = process.argv.slice(2);
const checkMode = args.includes("--check");
const checkTagIdx = args.indexOf("--check-tag");
const checkTagVal = checkTagIdx >= 0 ? args[checkTagIdx + 1] : null;
const targetVersion =
  !checkMode && args.length > 0 && !args[0].startsWith("--") ? args[0].replace(/^v/, "") : null;

if (targetVersion && !SEMVER_RE.test(targetVersion)) {
  console.error(`Invalid semver version: ${targetVersion}`);
  process.exit(1);
}

const currentVersion = readText("VERSION").trim();
if (!SEMVER_RE.test(currentVersion)) {
  console.error(`Invalid VERSION file contents: "${currentVersion}"`);
  process.exit(1);
}

const ver = targetVersion || currentVersion;
const coreVer = baseSemver(ver);
const quadVer = `${coreVer}.0`;

const targets = [
  {
    file: "extension/targets/manifest.base.json",
    extract: (txt) => JSON.parse(txt).version,
    update: (txt) => {
      const obj = JSON.parse(txt);
      obj.version = coreVer;
      return JSON.stringify(obj, null, 2) + "\n";
    },
    expected: coreVer,
  },
  {
    file: "scripts/package_deb.sh",
    extract: (txt) => (txt.match(/^VERSION="([^"]+)-1"$/m) || [])[1] || null,
    update: (txt) => txt.replace(/^VERSION="[^"]+"$/m, `VERSION="${ver}-1"`),
    expected: ver,
  },
  {
    file: "data/opendm.manifest",
    extract: (txt) => (txt.match(/<assemblyIdentity[\s\S]*?version="([^"]+)"/) || [])[1] || null,
    update: (txt) =>
      txt.replace(/(<assemblyIdentity[\s\S]*?version=")[^"]+(")/, `$1${quadVer}$2`),
    expected: quadVer,
  },
  {
    file: "docs/index.html",
    extract: (txt) => (txt.match(/"softwareVersion"\s*:\s*"([^"]+)"/) || [])[1] || null,
    update: (txt) => txt.replace(/("softwareVersion"\s*:\s*")[^"]+(")/, `$1${ver}$2`),
    expected: ver,
  },
  {
    file: "data/io.github.opendm.OpenDM.metainfo.xml",
    extract: (txt) => (txt.match(/<release\s+version="([^"]+)"/) || [])[1] || null,
    update: (txt) => {
      if (new RegExp(`<release\\s+version="${ver.replace(/\./g, "\\.")}"`).test(txt)) {
        return txt;
      }
      const entry =
        `    <release version="${ver}" date="${todayIso()}">\n` +
        `      <description>\n` +
        `        <p>OpenDM ${ver} release. See CHANGELOG.md for details.</p>\n` +
        `      </description>\n` +
        `    </release>\n`;
      return txt.replace(/(<releases>\s*\n)/, `$1${entry}`);
    },
    expected: ver,
  },
];

if (targetVersion) {
  writeText("VERSION", ver + "\n");
  for (const t of targets) {
    const before = readText(t.file);
    const after = t.update(before);
    if (after !== before) {
      writeText(t.file, after);
      console.log(`Updated ${t.file} -> ${t.expected}`);
    } else {
      console.log(`Unchanged ${t.file} (${t.expected})`);
    }
  }
  console.log(`Version bumped to ${ver}. Remember to update CHANGELOG.md if needed.`);
  process.exit(0);
}

let ok = true;
for (const t of targets) {
  const txt = readText(t.file);
  const actual = t.extract(txt);
  if (actual !== t.expected) {
    console.error(`Mismatch in ${t.file}: found "${actual}", expected "${t.expected}" (VERSION=${currentVersion})`);
    ok = false;
  } else {
    console.log(`OK ${t.file}: ${actual}`);
  }
}

if (checkTagVal) {
  const normTag = checkTagVal.replace(/^refs\/tags\//, "").replace(/^v/, "");
  if (normTag !== currentVersion) {
    console.error(`Tag mismatch: tag "${checkTagVal}" does not match VERSION "${currentVersion}"`);
    ok = false;
  } else {
    console.log(`OK tag: ${checkTagVal}`);
  }
}

if (!ok) {
  console.error(`\nRun: node scripts/bump_version.mjs ${currentVersion}`);
  process.exit(1);
}
console.log(`All version references match VERSION (${currentVersion}).`);

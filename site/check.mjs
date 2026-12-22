// Checks the built site in site/dist/ without a browser and without the network:
//  1. every relative href and src resolves to a file in dist/, and every #anchor exists;
//  2. every link into this repository on GitHub (blob/tree/raw on main) names a path that
//     exists in the checkout. Paths missing here are listed and fail the check, unless
//     ALLOW_DANGLING=1 (useful on a branch before the pieces it links to are merged);
//  3. the text has no en or em dashes (the house style) and no IPv4 addresses;
//  4. every image the content references exists (in dist/ for relative paths, and for
//     assets/ also in site/assets/), and every <img> has alt text;
//  5. every ```mermaid block in the content was rendered to an inline <svg>, and no mermaid
//     source survives as a code block.
// External links are listed, not fetched.

import fs from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";

const here = path.dirname(fileURLToPath(import.meta.url));
const repo = path.resolve(here, "..");
const dist = process.env.SITE_OUT_DIR ? path.resolve(process.env.SITE_OUT_DIR) : path.join(here, "dist");
const contentDir = process.env.SITE_CONTENT_DIR ? path.resolve(process.env.SITE_CONTENT_DIR) : path.join(here, "content");
const REPO_PREFIXES = [
  "https://github.com/chrisns/visonic-esphome/blob/main/",
  "https://github.com/chrisns/visonic-esphome/tree/main/",
  "https://raw.githubusercontent.com/chrisns/visonic-esphome/main/",
];

const problems = [];
const dangling = new Set();
const external = new Set();

const pages = fs.readdirSync(dist).filter((f) => f.endsWith(".html"));
const ids = new Map();
for (const p of pages) {
  const html = fs.readFileSync(path.join(dist, p), "utf8");
  ids.set(p, new Set([...html.matchAll(/\sid="([^"]+)"/g)].map((m) => m[1])));
}

function decode(s) {
  // &amp; last, or "&amp;quot;" would be decoded twice.
  return s.replace(/&quot;/g, '"').replace(/&amp;/g, "&");
}

for (const p of pages) {
  const html = fs.readFileSync(path.join(dist, p), "utf8");
  for (const m of html.matchAll(/\s(?:href|src)="([^"]*)"/g)) {
    const link = decode(m[1]);
    if (/^(mailto:|data:)/.test(link)) continue;
    if (/^https?:\/\//.test(link)) {
      const inner = /blueprint_url=([^&]+)/.exec(link);
      const target = inner ? decodeURIComponent(inner[1]) : link;
      const prefix = REPO_PREFIXES.find((pre) => target.startsWith(pre));
      if (prefix) {
        const rel = target.slice(prefix.length).replace(/[#?].*$/, "");
        if (!fs.existsSync(path.join(repo, rel))) dangling.add(rel);
      } else {
        external.add(link);
      }
      continue;
    }
    const [file, anchor] = link.split("#");
    const targetFile = file === "" ? p : file;
    if (!fs.existsSync(path.join(dist, targetFile))) {
      problems.push(`${p}: broken link ${link}`);
      continue;
    }
    if (anchor && targetFile.endsWith(".html") && !ids.get(targetFile)?.has(anchor)) {
      problems.push(`${p}: missing anchor ${link}`);
    }
  }
  const text = html.replace(/<[^>]+>/g, " ");
  if (/[\u2013\u2014]/.test(text)) problems.push(`${p}: contains an en or em dash`);
  const ip = /\b(?:\d{1,3}\.){3}\d{1,3}\b/.exec(text);
  if (ip) problems.push(`${p}: contains an IPv4-looking address ${ip[0]}`);
}

// 4. Images referenced from the Markdown sources, so a missing file is caught even when the
// renderer would drop or rewrite the reference.
let images = 0;
let mermaidSource = 0;
for (const f of fs.readdirSync(contentDir).filter((n) => n.endsWith(".md"))) {
  const md = fs.readFileSync(path.join(contentDir, f), "utf8");
  for (const m of md.matchAll(/!\[([^\]]*)\]\(\s*<?([^)\s>]+)>?(?:\s+"[^"]*")?\s*\)/g)) {
    images += 1;
    const src = m[2];
    if (!m[1].trim()) problems.push(`${f}: image ${src} has no alt text`);
    if (/^(https?:|data:)/.test(src)) continue;
    if (!fs.existsSync(path.join(path.dirname(contentDir), src)) && !fs.existsSync(path.join(here, src))) {
      problems.push(`${f}: image ${src} does not exist`);
    }
  }
  for (const m of md.matchAll(/<img\s[^>]*src="([^"]+)"/g)) {
    images += 1;
    if (!/^(https?:|data:)/.test(m[1]) && !fs.existsSync(path.join(here, m[1]))) problems.push(`${f}: image ${m[1]} does not exist`);
  }
  mermaidSource += [...md.matchAll(/^\s*(?:```|~~~)\s*mermaid\s*$/gm)].length;
}
let mermaidRendered = 0;
for (const p of pages) {
  const html = fs.readFileSync(path.join(dist, p), "utf8");
  for (const m of html.matchAll(/<img\b[^>]*>/g)) {
    if (!/\salt="[^"]+"/.test(m[0])) problems.push(`${p}: <img> without alt text: ${m[0].slice(0, 80)}`);
  }
  if (/language-mermaid/.test(html)) problems.push(`${p}: a mermaid block was left as code`);
  for (const m of html.matchAll(/<figure class="diagram diagram--mermaid[^"]*"[^>]*>([\s\S]*?)<\/figure>/g)) {
    if (/^<svg[\s>][\s\S]*<\/svg>$/.test(m[1].trim())) mermaidRendered += 1;
    else problems.push(`${p}: a mermaid figure has no SVG`);
  }
}
if (mermaidRendered !== mermaidSource) {
  problems.push(`${mermaidSource} mermaid blocks in the content but ${mermaidRendered} rendered diagrams in the site`);
}

console.log(`checked ${pages.length} pages, ${images} image references, ${mermaidRendered} mermaid diagrams`);
console.log(`checked ${pages.length} pages, ${external.size} external links (not fetched)`);
if (dangling.size) {
  console.log(`repository paths linked but not in this checkout (${dangling.size}):`);
  for (const d of [...dangling].sort()) console.log(`  ${d}`);
  if (process.env.ALLOW_DANGLING !== "1") problems.push("repository paths missing (set ALLOW_DANGLING=1 to allow)");
}
if (problems.length) {
  for (const pr of problems) console.error(`FAIL ${pr}`);
  process.exit(1);
}
console.log("site check passed");

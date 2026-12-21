// Builds the GitHub Pages site from site/content/*.md into site/dist/.
//
// Dependencies: marked (Markdown), @chrisns/design (the CNS design system: tokens.css and
// colors_and_type.css, copied into dist/css/ as they are; site.css builds the docs layout on its
// tokens), and @mermaid-js/mermaid-cli with puppeteer, which render ```mermaid blocks to inline SVG
// at build time. site/assets/ is copied to dist/assets/.
//
// Markdown beyond GitHub-flavoured Markdown, all of which also reads well on GitHub:
//   > [!WARNING]                        a callout; also NOTE, TIP, IMPORTANT, CAUTION
//   > Text of the callout.
//
//   ```mermaid                          a diagram, rendered to SVG; a block that fails stops the build
//   flowchart LR
//     A --> B
//   ```
//
//   ![Alt text](assets/x.svg "Caption") an image alone in its paragraph becomes a figure with a caption
//
// Each content file starts with a small front matter block:
//   ---
//   title: Install
//   nav: Install
//   order: 4
//   description: One line for the page's meta description.
//   ---
// The output file is the content file's name with .html (index.md becomes index.html).
//
// Two placeholders are filled at build time:
//   <!-- BLUEPRINTS -->   a table of blueprints/automation/visonic/*.yaml with import buttons
//   <!-- PANELS -->       a list of examples/panels/*.yaml
// Both are read from the repository, so no file name is guessed.

import fs from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { createRequire } from "node:module";
import { Marked } from "marked";

const here = path.dirname(fileURLToPath(import.meta.url));
const repo = path.resolve(here, "..");
// SITE_CONTENT_DIR and SITE_OUT_DIR point the build elsewhere (a test fixture, a preview).
const contentDir = process.env.SITE_CONTENT_DIR ? path.resolve(process.env.SITE_CONTENT_DIR) : path.join(here, "content");
const outDir = process.env.SITE_OUT_DIR ? path.resolve(process.env.SITE_OUT_DIR) : path.join(here, "dist");
// Images and diagrams referenced from the content, copied to dist/assets/ as they are.
const assetsDir = path.join(here, "assets");
const require = createRequire(import.meta.url);

export const REPO_SLUG = "chrisns/visonic-esphome";
export const REPO_URL = `https://github.com/${REPO_SLUG}`;
export const RAW_URL = `https://raw.githubusercontent.com/${REPO_SLUG}/main`;
export const SITE_URL = "https://chrisns.github.io/visonic-esphome/";
// The same my.home-assistant.io badge as blueprints/README.md.
const BADGE_URL = "https://my.home-assistant.io/badges/blueprint_import.svg";

function designDir() {
  if (process.env.CNS_DESIGN_DIR) return path.resolve(process.env.CNS_DESIGN_DIR);
  return path.dirname(require.resolve("@chrisns/design/package.json"));
}

function frontMatter(text, file) {
  const m = /^---\n([\s\S]*?)\n---\n/.exec(text);
  if (!m) throw new Error(`${file}: no front matter`);
  const meta = {};
  for (const line of m[1].split("\n")) {
    const i = line.indexOf(":");
    if (i > 0) meta[line.slice(0, i).trim()] = line.slice(i + 1).trim();
  }
  for (const key of ["title", "nav", "order"]) {
    if (!meta[key]) throw new Error(`${file}: front matter has no ${key}`);
  }
  meta.order = Number(meta.order);
  return { meta, body: text.slice(m[0].length) };
}

function escapeHtml(s) {
  return s.replace(/&/g, "&amp;").replace(/</g, "&lt;").replace(/>/g, "&gt;").replace(/"/g, "&quot;");
}

function slugify(text) {
  return text
    .toLowerCase()
    .replace(/<[^>]+>/g, "")
    .replace(/&[a-z]+;/g, "")
    .replace(/[^a-z0-9 -]/g, "")
    .trim()
    .replace(/\s+/g, "-");
}

// The blueprint's own name and description, read without a YAML parser: the two keys sit
// directly under `blueprint:` in every Home Assistant blueprint.
function blueprintInfo(file) {
  const text = fs.readFileSync(file, "utf8");
  const name = /^\s{2}name:\s*(.+)$/m.exec(text);
  const clean = (s) => (s || "").replace(/^["']|["']$/g, "").replace(/\s+/g, " ").trim();
  let description = "";
  const lines = text.split("\n");
  const at = lines.findIndex((l) => /^\s{2}description:/.test(l));
  if (at >= 0) {
    const rest = lines[at].replace(/^\s{2}description:\s*/, "");
    if (rest && !/^[>|][-+]?$/.test(rest)) {
      description = rest;
    } else {
      // A block scalar: the lines indented deeper than the key.
      const block = [];
      for (let i = at + 1; i < lines.length && (/^\s{4}/.test(lines[i]) || lines[i].trim() === ""); i++) block.push(lines[i]);
      description = block.join(" ");
    }
  }
  return { name: clean(name && name[1]) || path.basename(file, ".yaml"), description: clean(description) };
}

function blueprintTable() {
  const dir = path.join(repo, "blueprints", "automation", "visonic");
  const files = fs.existsSync(dir) ? fs.readdirSync(dir).filter((f) => f.endsWith(".yaml")).sort() : [];
  if (files.length === 0) {
    return '<p class="note">No blueprints are in this build of the site yet. They live in <code>blueprints/automation/visonic/</code> in the repository.</p>';
  }
  const rows = files.map((f) => {
    const info = blueprintInfo(path.join(dir, f));
    const raw = `${RAW_URL}/blueprints/automation/visonic/${f}`;
    const importUrl = `https://my.home-assistant.io/redirect/blueprint_import/?blueprint_url=${encodeURIComponent(raw)}`;
    const source = `${REPO_URL}/blob/main/blueprints/automation/visonic/${f}`;
    return `<tr><td><strong>${escapeHtml(info.name)}</strong><br><code>${escapeHtml(f)}</code></td><td>${escapeHtml(info.description)}</td><td class="nowrap"><a class="btn-import-badge" href="${importUrl}"><img src="${BADGE_URL}" alt="Import blueprint into Home Assistant"></a><br><a href="${source}">Source</a></td></tr>`;
  });
  return `<table class="blueprints"><thead><tr><th>Blueprint</th><th>What it does</th><th>Import</th></tr></thead><tbody>\n${rows.join("\n")}\n</tbody></table>`;
}

function panelList() {
  const dir = path.join(repo, "examples", "panels");
  const files = fs.existsSync(dir) ? fs.readdirSync(dir).filter((f) => f.endsWith(".yaml")).sort() : [];
  if (files.length === 0) {
    return '<p class="note">The per-panel example builds live in <code>examples/panels/</code> in the repository.</p>';
  }
  const items = files.map((f) => `<li><a href="${REPO_URL}/blob/main/examples/panels/${f}"><code>examples/panels/${escapeHtml(f)}</code></a></li>`);
  return `<ul>\n${items.join("\n")}\n</ul>`;
}

// ---------------------------------------------------------------------------------------------
// Callouts. GitHub's alert syntax, so the same Markdown reads well on GitHub:
//   > [!WARNING]
//   > Never connect the panel's supply pin to the ESP32's 3V3 pin.
// Types: NOTE, TIP, IMPORTANT, WARNING, CAUTION. Any other [!X] is a build error.
export const CALLOUTS = { NOTE: "Note", TIP: "Tip", IMPORTANT: "Important", WARNING: "Warning", CAUTION: "Caution" };
const CALLOUT_RE = /^\[!([A-Za-z]+)\][ \t]*(?:\n|$)/;

// ---------------------------------------------------------------------------------------------
// Mermaid, rendered to inline SVG at build time with @mermaid-js/mermaid-cli and the headless
// Chrome that puppeteer installs. No mermaid JavaScript reaches the browser. A block that does
// not render stops the build.

// Design system tokens as hex (mermaid's colour maths cannot read var() or oklch).
const MERMAID_THEME = {
  theme: "base",
  securityLevel: "strict",
  // HTML labels wrap in the browser with the page's own font, so a label never breaks mid-word.
  htmlLabels: true,
  flowchart: { htmlLabels: true, curve: "basis", padding: 12 },
  sequence: { useMaxWidth: true },
  themeVariables: {
    fontFamily: '"Hanken Grotesk", ui-sans-serif, system-ui, sans-serif',
    fontSize: "16px",
    background: "#FBF8F2", // --bone
    primaryColor: "#FBF8F2", // --bone
    primaryTextColor: "#14110F", // --ink
    primaryBorderColor: "#14110F", // --ink
    secondaryColor: "#EBE4D8", // --paper-2
    secondaryTextColor: "#14110F",
    secondaryBorderColor: "#5C544C", // --ink-3
    tertiaryColor: "#F4EFE7", // --paper
    tertiaryTextColor: "#14110F",
    tertiaryBorderColor: "#DDD3C2", // --paper-3
    lineColor: "#2A2622", // --ink-2
    textColor: "#14110F",
    mainBkg: "#FBF8F2",
    nodeBorder: "#14110F",
    clusterBkg: "#F4EFE7",
    clusterBorder: "#DDD3C2",
    edgeLabelBackground: "#FBF8F2", // --bone, the figure background
    titleColor: "#14110F",
    noteBkgColor: "#EBE4D8",
    noteTextColor: "#14110F",
    noteBorderColor: "#B30E61", // --pink-deep
    actorBkg: "#FBF8F2",
    actorBorder: "#14110F",
    actorTextColor: "#14110F",
    actorLineColor: "#5C544C",
    signalColor: "#2A2622",
    signalTextColor: "#14110F",
    labelBoxBkgColor: "#EBE4D8",
    labelBoxBorderColor: "#14110F",
    labelTextColor: "#14110F",
    loopTextColor: "#14110F",
    activationBkgColor: "#EBE4D8",
    activationBorderColor: "#B30E61",
    sequenceNumberColor: "#FBF8F2",
    // State diagrams and the like pick their accent from here.
    altBackground: "#EBE4D8",
    errorBkgColor: "#B30E61",
    errorTextColor: "#FBF8F2",
  },
};
const MERMAID_FONT_CSS = "https://fonts.googleapis.com/css2?family=Hanken+Grotesk:wght@400;600&display=swap";

class MermaidRenderer {
  constructor() {
    this.browser = null;
    this.count = 0;
  }
  async render(definition, svgId) {
    if (!this.browser) {
      const puppeteer = (await import("puppeteer")).default;
      // GitHub's ubuntu-24.04 runners restrict unprivileged user namespaces, which Chrome's
      // sandbox needs; the input here is our own Markdown, so the sandbox adds nothing.
      const args = process.platform === "linux" ? ["--no-sandbox", "--disable-setuid-sandbox"] : [];
      this.browser = await puppeteer.launch({ headless: true, args });
    }
    const { renderMermaid } = await import("@mermaid-js/mermaid-cli");
    const options = (fontCSS) => ({
      backgroundColor: "transparent",
      mermaidConfig: MERMAID_THEME,
      svgId,
      fontEmbed: false,
      customFontCSS: fontCSS,
    });
    let data;
    try {
      // Measure labels in the font the page shows them in.
      ({ data } = await renderMermaid(this.browser, definition, "svg", options([{ cssUrl: new URL(MERMAID_FONT_CSS), allowParentDirectoryLevel: 0 }])));
    } catch (e) {
      if (!/stylesheet/i.test(String(e && e.message))) throw e;
      // Offline: render anyway; the labels are measured in a fallback font.
      console.warn(`site: ${svgId}: web font unavailable, measuring labels in a fallback font`);
      ({ data } = await renderMermaid(this.browser, definition, "svg", options([])));
    }
    let svg = Buffer.from(data).toString("utf8").replace(/^<\?xml[^>]*>\s*/, "");
    if (!/^<svg[\s>]/.test(svg) || !svg.includes("</svg>")) throw new Error("mermaid produced no SVG");
    // Mermaid writes width="100%" and an inline max-width of the diagram's natural size: it
    // shrinks on a phone and never grows past the size its text was measured at.
    this.count += 1;
    return svg;
  }
  async close() {
    if (this.browser) await this.browser.close();
  }
}

// ---------------------------------------------------------------------------------------------

const ICONS = {
  github:
    '<svg aria-hidden="true" viewBox="0 0 16 16" width="18" height="18"><path fill="currentColor" d="M8 0C3.58 0 0 3.58 0 8c0 3.54 2.29 6.53 5.47 7.59.4.07.55-.17.55-.38 0-.19-.01-.82-.01-1.49-2.01.37-2.53-.49-2.69-.94-.09-.23-.48-.94-.82-1.13-.28-.15-.68-.52-.01-.53.63-.01 1.08.58 1.23.82.72 1.21 1.87.87 2.33.66.07-.52.28-.87.51-1.07-1.78-.2-3.64-.89-3.64-3.95 0-.87.31-1.59.82-2.15-.08-.2-.36-1.02.08-2.12 0 0 .67-.21 2.2.82.64-.18 1.32-.27 2-.27.68 0 1.36.09 2 .27 1.53-1.04 2.2-.82 2.2-.82.44 1.1.16 1.92.08 2.12.51.56.82 1.27.82 2.15 0 3.07-1.87 3.75-3.65 3.95.29.25.54.73.54 1.48 0 1.07-.01 1.93-.01 2.2 0 .21.15.46.55.38A8.013 8.013 0 0016 8c0-4.42-3.58-8-8-8z"/></svg>',
};

function navList(nav, file) {
  return nav
    .map(
      (p) =>
        `<li><a href="${p.out}"${p.out === file ? ' aria-current="page"' : ""}>${escapeHtml(p.nav)}</a></li>`,
    )
    .join("\n");
}

// The on-page contents appear only on long pages: four or more sections.
const TOC_MIN = 4;

function page({ meta, html, toc, nav, file }) {
  const items = navList(nav, file);
  const current = nav.find((p) => p.out === file);
  const tocList = toc.map((t) => `<li><a href="#${t.id}">${t.text}</a></li>`).join("");
  const hasToc = toc.length >= TOC_MIN;
  const title = meta.order === 1 ? "visonic-esphome: an open-source PowerLink module" : `${meta.title} | visonic-esphome`;
  return `<!doctype html>
<html lang="en-GB">
  <head>
    <meta charset="utf-8">
    <meta name="viewport" content="width=device-width, initial-scale=1">
    <title>${escapeHtml(title)}</title>
    <meta name="description" content="${escapeHtml(meta.description || "An open-source PowerLink module for Visonic PowerMaster panels, running on an ESP32 with ESPHome.")}">
    <meta name="color-scheme" content="light">
    <link rel="canonical" href="${SITE_URL}${file === "index.html" ? "" : file}">
    <link rel="stylesheet" href="css/colors_and_type.css">
    <link rel="stylesheet" href="css/site.css">
  </head>
  <body>
    <a class="skip-link" href="#content">Skip to content</a>
    <header class="topbar">
      <div class="topbar-inner">
        <a class="brand" href="index.html" aria-label="visonic-esphome home">
          <span class="brand-a">visonic</span><span class="brand-dot" aria-hidden="true"></span><span class="brand-b">esphome</span>
        </a>
        <span class="topbar-tag">An open-source PowerLink module for PowerMaster panels</span>
        <a class="topbar-gh" href="${REPO_URL}" aria-label="Source on GitHub">${ICONS.github}<span>GitHub</span></a>
      </div>
      <details class="mobile-nav">
        <summary><span class="label">Menu</span><span class="mobile-nav-current">${escapeHtml(current ? current.nav : "")}</span></summary>
        <nav aria-label="Site (menu)">
          <ul>
${items}
          </ul>
        </nav>
      </details>
    </header>

    <div class="shell${hasToc ? " has-toc" : ""}">
      <nav class="sidebar" aria-label="Site">
        <p class="label sidebar-label">Documentation</p>
        <ul>
${items}
        </ul>
      </nav>

      <main id="content" class="doc" tabindex="-1">
        <header class="doc-header">
          <p class="eyebrow">${escapeHtml(meta.eyebrow || "Documentation")}</p>
          <h1>${escapeHtml(meta.title)}</h1>
          ${meta.description ? `<p class="doc-lede">${escapeHtml(meta.description)}</p>` : ""}
        </header>
        ${
          hasToc
            ? `<details class="toc-inline"><summary>On this page</summary><ol>${tocList}</ol></details>`
            : ""
        }
        <div class="prose">
${html}
        </div>
        <footer class="doc-footer">
          <p>visonic-esphome is not affiliated with, endorsed by or supported by Visonic, Tyco or Johnson Controls. Product names are used only to say what it works with.</p>
          <p>Built on <a href="https://github.com/davesmeghead/pyvisonic">pyvisonic</a> and the <a href="https://github.com/davesmeghead/visonic">visonic</a> Home Assistant integration by davesmeghead. <a href="${REPO_URL}">Source on GitHub</a>.</p>
        </footer>
      </main>
      ${
        hasToc
          ? `<nav class="toc-side" aria-label="On this page"><p class="label">On this page</p><ol>${tocList}</ol></nav>`
          : ""
      }
    </div>
  </body>
</html>
`;
}

function copyDir(from, to) {
  if (!fs.existsSync(from)) return 0;
  let n = 0;
  fs.mkdirSync(to, { recursive: true });
  for (const entry of fs.readdirSync(from, { withFileTypes: true })) {
    if (entry.name.startsWith(".")) continue;
    const a = path.join(from, entry.name);
    const b = path.join(to, entry.name);
    if (entry.isDirectory()) n += copyDir(a, b);
    else {
      fs.copyFileSync(a, b);
      n += 1;
    }
  }
  return n;
}

export async function build() {
  const files = fs.readdirSync(contentDir).filter((f) => f.endsWith(".md")).sort();
  const pages = files.map((f) => {
    const { meta, body } = frontMatter(fs.readFileSync(path.join(contentDir, f), "utf8"), f);
    return { meta, body, out: f.replace(/\.md$/, ".html"), nav: meta.nav, order: meta.order, src: f };
  });
  pages.sort((a, b) => a.order - b.order);

  fs.rmSync(outDir, { recursive: true, force: true });
  fs.mkdirSync(path.join(outDir, "css"), { recursive: true });

  const design = designDir();
  fs.copyFileSync(path.join(design, "tokens.css"), path.join(outDir, "css", "tokens.css"));
  // colors_and_type.css imports tokens.css by a relative path, which the copy keeps.
  fs.copyFileSync(path.join(design, "colors_and_type.css"), path.join(outDir, "css", "colors_and_type.css"));
  fs.copyFileSync(path.join(here, "site.css"), path.join(outDir, "css", "site.css"));
  const assets = copyDir(assetsDir, path.join(outDir, "assets"));
  // GitHub Pages: serve the files as they are.
  fs.writeFileSync(path.join(outDir, ".nojekyll"), "");

  const mermaid = new MermaidRenderer();
  const errors = [];
  try {
    for (const p of pages) {
      const toc = [];
      const used = new Set();
      const diagrams = [];
      const base = p.out.replace(/\.html$/, "");
      const marked = new Marked({ gfm: true });
      marked.use({
        walkTokens(token) {
          if (token.type === "code" && token.lang === "mermaid") {
            token.mermaidIndex = diagrams.length;
            diagrams.push(token.text);
          }
        },
        renderer: {
          heading({ tokens, depth }) {
            const text = this.parser.parseInline(tokens);
            let id = slugify(text) || "section";
            for (let n = 2; used.has(id); n++) id = `${slugify(text)}-${n}`;
            used.add(id);
            if (depth === 2) toc.push({ id, text });
            return `<h${depth} id="${id}">${text}</h${depth}>\n`;
          },
          code(token) {
            if (token.lang === "mermaid") return `<!--MERMAID:${token.mermaidIndex}-->\n`;
            const lang = (token.lang || "").split(/\s/)[0];
            const cls = lang ? ` class="language-${escapeHtml(lang)}"` : "";
            const label = lang ? `<span class="code-lang" aria-hidden="true">${escapeHtml(lang)}</span>` : "";
            return `<div class="code-block">${label}<pre tabindex="0"><code${cls}>${escapeHtml(token.text)}</code></pre></div>\n`;
          },
          blockquote({ tokens }) {
            const first = tokens[0];
            const m = first && first.type === "paragraph" ? CALLOUT_RE.exec(first.raw) : null;
            if (!m) return `<blockquote>\n${this.parser.parse(tokens)}</blockquote>\n`;
            const type = m[1].toUpperCase();
            if (!CALLOUTS[type]) {
              errors.push(`${p.src}: unknown callout [!${m[1]}] (use ${Object.keys(CALLOUTS).join(", ")})`);
              return "";
            }
            const rest = first.raw.slice(m[0].length).trim();
            const body = (rest ? this.parser.parse(marked.lexer(rest)) : "") + this.parser.parse(tokens.slice(1));
            const strong = type === "WARNING" || type === "CAUTION";
            return `<aside class="callout callout--${type.toLowerCase()}" role="note" aria-label="${CALLOUTS[type]}">
<p class="callout-title"><span class="callout-mark" aria-hidden="true">${strong ? "!" : type === "TIP" ? "+" : "i"}</span>${CALLOUTS[type]}</p>
${body}</aside>\n`;
          },
          table(token) {
            const head = token.header
              .map((c, i) => `<th${token.align[i] ? ` style="text-align:${token.align[i]}"` : ""}>${this.parser.parseInline(c.tokens)}</th>`)
              .join("");
            const rows = token.rows
              .map(
                (r) =>
                  `<tr>${r
                    .map((c, i) => `<td${token.align[i] ? ` style="text-align:${token.align[i]}"` : ""}>${this.parser.parseInline(c.tokens)}</td>`)
                    .join("")}</tr>`,
              )
              .join("\n");
            const cols = token.header.length;
            return `<div class="table-wrap" role="region" aria-label="Table" tabindex="0"><table style="--cols:${cols}" class="cols-${Math.min(cols, 5)}"><thead><tr>${head}</tr></thead><tbody>\n${rows}\n</tbody></table></div>\n`;
          },
          paragraph({ tokens }) {
            // A paragraph that is only an image becomes a figure. The image title, if any,
            // is its caption: ![Alt text](assets/x.svg "Caption shown under the figure").
            const only = tokens.filter((t) => !(t.type === "text" && t.raw.trim() === ""));
            if (only.length === 1 && only[0].type === "image") {
              const img = only[0];
              const cap = img.title ? `<figcaption>${escapeHtml(img.title)}</figcaption>` : "";
              return `<figure class="figure"><a href="${escapeHtml(img.href)}" class="figure-link"><img src="${escapeHtml(img.href)}" alt="${escapeHtml(img.text)}" loading="lazy"></a>${cap}</figure>\n`;
            }
            return `<p>${this.parser.parseInline(tokens)}</p>\n`;
          },
        },
      });
      let md = p.body.replace("<!-- BLUEPRINTS -->", blueprintTable()).replace("<!-- PANELS -->", panelList());
      // Links between pages are written as page.md in the sources, so they also work on GitHub.
      md = md.replace(/\]\(([a-z0-9-]+)\.md(#[^)]*)?\)/g, "]($1.html$2)");
      let html = marked.parse(md);
      for (let i = 0; i < diagrams.length; i++) {
        let svg;
        try {
          svg = await mermaid.render(diagrams[i], `mermaid-${base}-${i + 1}`);
        } catch (e) {
          errors.push(`${p.src}: mermaid block ${i + 1} did not render: ${String(e.message || e).split("\n")[0]}`);
          continue;
        }
        // A wide diagram (a long left-to-right flowchart) would shrink to unreadable text on a
        // phone; the CSS gives it a minimum width there and lets the figure scroll sideways.
        const vb = /viewBox="[\d.-]+ [\d.-]+ ([\d.]+) /.exec(svg);
        const w = vb ? Math.round(Number(vb[1])) : 0;
        const wide = w > 480 ? ` diagram--wide" style="--diagram-w:${w}px` : "";
        html = html.replace(
          `<!--MERMAID:${i}-->`,
          `<figure class="diagram diagram--mermaid${wide}" role="group" tabindex="0" aria-label="Diagram ${i + 1}">${svg}</figure>`,
        );
      }
      fs.writeFileSync(path.join(outDir, p.out), page({ meta: p.meta, html, toc, nav: pages, file: p.out }));
    }
  } finally {
    await mermaid.close();
  }
  if (errors.length) {
    for (const e of errors) console.error(`FAIL ${e}`);
    throw new Error(`site build failed with ${errors.length} error(s)`);
  }
  console.log(
    `site: ${pages.length} pages, ${mermaid.count} mermaid diagrams, ${assets} assets written to ${path.relative(repo, outDir) || outDir}/ (design system from ${design})`,
  );
}

if (import.meta.url === `file://${process.argv[1]}`) {
  build().catch((e) => {
    console.error(e.message || e);
    process.exit(1);
  });
}

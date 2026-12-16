#!/usr/bin/env node
// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * Download the in-game manual (操作説明, https://dya.jp/manual/) into
 * src/original/manual/ so it can be read offline.
 *
 * Only pages and assets under /manual/ are followed. Like the rest of
 * src/original, the downloaded files are copyrighted and must stay out of git.
 */
'use strict';

const fs = require('fs');
const path = require('path');

const BASE = 'https://dya.jp/manual/';
const DEST = path.resolve(__dirname, '..', 'src', 'original', 'manual');

const queue = ['index.html'];
const seen = new Set();
const refRe = /(?:href|src)\s*=\s*"([^"#?]+)/gi;
const cssUrlRe = /url\(\s*['"]?([^'")#?]+)/gi;

async function fetchBytes(url) {
  const res = await fetch(url);
  if (!res.ok) throw new Error(`HTTP ${res.status} for ${url}`);
  return Buffer.from(await res.arrayBuffer());
}

function collect(text, fromUrl, isCss) {
  const found = [];
  const re = isCss ? cssUrlRe : refRe;
  re.lastIndex = 0;
  let m;
  while ((m = re.exec(text)) !== null) {
    const target = new URL(m[1], fromUrl);
    if (target.origin !== 'https://dya.jp') continue;
    if (!target.pathname.startsWith('/manual/')) continue;
    // PDFs (character sheets) are not bundled; their links open online.
    if (/\.pdf$/i.test(target.pathname)) continue;
    found.push(target.pathname.slice('/manual/'.length));
  }
  return found;
}

(async () => {
  while (queue.length) {
    const rel = queue.shift();
    if (seen.has(rel)) continue;
    seen.add(rel);
    const url = BASE + rel;
    const bytes = await fetchBytes(url);
    const out = path.join(DEST, rel);
    fs.mkdirSync(path.dirname(out), { recursive: true });
    fs.writeFileSync(out, bytes);
    const isHtml = /\.html?$/i.test(rel);
    const isCss = /\.css$/i.test(rel);
    if (isHtml || isCss) {
      for (const next of collect(bytes.toString('utf8'), url, isCss)) {
        if (!seen.has(next)) queue.push(next);
      }
    }
    console.log(`fetched ${rel} (${bytes.length} bytes)`);
  }
  console.log(`manual: ${seen.size} files -> ${path.relative(process.cwd(), DEST)}`);
})().catch((err) => {
  console.error(err.message);
  process.exit(1);
});

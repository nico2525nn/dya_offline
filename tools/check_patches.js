#!/usr/bin/env node
// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * Dev check: apply android/app/src/main/assets/setup/patches.json to the
 * original files in src/original/ (kept out of git) and report, for every
 * operation, how many times its anchor matched. Each must match exactly once.
 *
 * The same spec, with the same rules, is applied on the device by PatchEngine.java.
 */
'use strict';

const fs = require('fs');
const path = require('path');

const ROOT = path.resolve(__dirname, '..');
const SPEC = path.join(ROOT, 'android', 'app', 'src', 'main', 'assets', 'setup', 'patches.json');
const SRC = path.join(ROOT, 'src', 'original');

const spec = JSON.parse(fs.readFileSync(SPEC, 'utf8'));
let failures = 0;

for (const [file, ops] of Object.entries(spec.files)) {
  let text = fs.readFileSync(path.join(SRC, file), 'utf8').replace(/^﻿/, '');
  for (const op of ops) {
    let count;
    if (op.type === 'literal') {
      if (!op.from) throw new Error(`empty anchor in "${op.label}"`);
      count = text.split(op.from).length - 1;
      if (count === 1) text = text.split(op.from).join(op.to);
    } else if (op.type === 'regex') {
      const re = new RegExp(op.pattern, 'g');
      count = (text.match(re) || []).length;
      // Function replacer: the replacement text is literal, like Matcher.quoteReplacement in Java.
      if (count === 1) text = text.replace(re, () => op.to);
    } else {
      throw new Error(`unknown op type ${op.type}`);
    }
    const ok = count === 1;
    if (!ok) failures++;
    console.log(`${ok ? 'ok  ' : 'FAIL'} ${file}: ${op.label} (matches: ${count})`);
  }
}

console.log(failures ? `${failures} patch operation(s) did not match exactly once` : `all ${Object.values(spec.files).flat().length} patch operations matched once`);
process.exit(failures ? 1 : 0);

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
// SRC_DIR: another copy of the site files (e.g. a fresh download of the live site)
const SRC = process.env.SRC_DIR ? path.resolve(process.env.SRC_DIR) : path.join(ROOT, 'src', 'original');

const spec = JSON.parse(fs.readFileSync(SPEC, 'utf8'));
let failures = 0, skipped = 0;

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
    // optional operations that do not match are skipped on the device (the setup still succeeds)
    if (!ok && op.optional) skipped++; else if (!ok) failures++;
    console.log(`${ok ? 'ok  ' : op.optional ? 'skip' : 'FAIL'} ${file}: ${op.label}${op.optional ? ' [optional]' : ''} (matches: ${count})`);
  }
}

const total = Object.values(spec.files).flat().length;
if (failures) console.log(`${failures} required patch operation(s) did not match exactly once (the device keeps its previous copy)`);
else if (skipped) console.log(`required operations all matched; ${skipped} optional operation(s) would be skipped`);
else console.log(`all ${total} patch operations matched once`);
process.exit(failures ? 1 : skipped ? 2 : 0);

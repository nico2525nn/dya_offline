#!/usr/bin/env node
// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * Installed copies are patched again only when patchVersion in patches.json is another one. Changed patches with the old
 * number would reach nobody who has the game already, and nothing would say so. So tools/patches.lock has the number and
 * a hash of the patches (and of the lists of files to fetch) it stands for, and this fails when they no longer belong together.
 *   node tools/check_patch_version.js            checks (tools/test.sh)
 *   node tools/check_patch_version.js --accept   after raising patchVersion: writes the lock
 */
'use strict';
const fs = require('fs'), path = require('path'), crypto = require('crypto');
const LOCK = process.env.LOCK || path.join(__dirname, 'patches.lock');
const SPEC = process.env.SPEC || path.join(__dirname, '../android/app/src/main/assets/setup/patches.json');

const spec = JSON.parse(fs.readFileSync(SPEC, 'utf8')), version = spec.patchVersion;
delete spec.patchVersion;
const lists = ['game-files.txt', 'manual-files.txt'].map((f) => fs.readFileSync(path.join(path.dirname(SPEC), f), 'utf8'));
const hash = crypto.createHash('sha256').update(JSON.stringify([spec, lists])).digest('hex');
const [lockedVersion, lockedHash] = fs.existsSync(LOCK) ? fs.readFileSync(LOCK, 'utf8').trim().split(' ') : ['0', ''];
function fail(why) { console.error(why); process.exit(1); }

if (!Number.isInteger(version)) fail('patchVersion is not a number');
if (hash !== lockedHash && version <= +lockedVersion) fail(`the patches or the lists of files were changed: raise patchVersion above ${lockedVersion}, then node tools/check_patch_version.js --accept`);
if (version < +lockedVersion) fail(`patchVersion went back from ${lockedVersion} to ${version}`);
if (process.argv[2] === '--accept') fs.writeFileSync(LOCK, `${version} ${hash}\n`);
else if (hash !== lockedHash || version !== +lockedVersion) fail('patchVersion is new: node tools/check_patch_version.js --accept');
console.log(`ok   patches: version ${version}`);

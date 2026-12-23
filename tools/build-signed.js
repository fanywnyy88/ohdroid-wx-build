#!/usr/bin/env node
// Usage: node build-signed.js PROJECT SIGNING_JSON [release]
// The default builds a debug HAP (assembleHap). The release form builds the
// signed .app package that AppGallery Connect accepts (assembleApp).
'use strict';

const fs = require('fs');
const path = require('path');
const { spawnSync } = require('child_process');

const project = process.argv[2] || process.cwd();
const signingPath = process.argv[3] || path.join(project, '.local', 'agc-signing.json');
const releaseApp = process.argv[4] === 'release';
const profilePath = path.join(project, 'build-profile.json5');

const original = fs.readFileSync(profilePath, 'utf8');
const signing = JSON.parse(fs.readFileSync(signingPath, 'utf8'));
const profile = JSON.parse(original);
if (!Array.isArray(signing) || signing.length === 0)
    throw new Error('signing config is empty');
profile.app.signingConfigs = signing;
if (releaseApp && (!Array.isArray(profile.app.buildModeSet) || profile.app.buildModeSet.length === 0))
    profile.app.buildModeSet = [{ name: 'debug' }, { name: 'release' }];
for (const product of profile.app.products) {
    product.signingConfig = signing[0].name;
    if (releaseApp) {
        product.buildOption = product.buildOption || {};
        product.buildOption.packOptions = product.buildOption.packOptions || {};
        product.buildOption.packOptions.appWithSignedPkg = true;
    }
}

fs.writeFileSync(profilePath, JSON.stringify(profile, null, 2) + '\n');
try {
    const hvigorw = process.env.HVIGORW || 'hvigorw';
    const args = [];
    // assembleApp is a project-level task; module mode only knows assembleHap.
    if (!releaseApp)
        args.push('--mode', 'module');
    args.push(
        '-p', 'product=default',
        '-p', releaseApp ? 'buildMode=release' : 'buildMode=debug',
        releaseApp ? 'assembleApp' : 'assembleHap',
        '--no-daemon');
    const result = spawnSync(hvigorw, args, { cwd: project, env: process.env, stdio: 'inherit' });
    process.exitCode = result.status === null ? 1 : result.status;
} finally {
    fs.writeFileSync(profilePath, original);
}

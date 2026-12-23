#!/usr/bin/env node
// Host-side check of the ctl Launch option bitfield.
//
// Runs the EXACT shipped LaunchOptions.ets: a folder launch carries only
// WINETONG_CTL_OPEN_DIRECTORY, because winetong_ctl.c rejects any renderer or
// Windows version alongside it. The product media reports DXVK, so the app's
// default renderer is normally nonzero; leaking it turned every "open this
// folder in Wine" request into EINVAL (observed on the Pad 2026-12-01).
//
// Usage:
//   WINETONG_TS_LIB=<typescript npm package dir> \
//     node winetong/tests/launch-options-test.mjs
import { createRequire } from 'node:module';
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import path from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';

const scriptDir = path.dirname(fileURLToPath(import.meta.url));
const sourcePath = path.join(scriptDir, '..', 'entry', 'src', 'main', 'ets', 'service',
  'LaunchOptions.ets');
const tsLibDir = process.env.WINETONG_TS_LIB;
if (!tsLibDir) {
  console.error('Set WINETONG_TS_LIB to a TypeScript npm package directory');
  process.exit(2);
}
const require = createRequire(import.meta.url);
const ts = require(tsLibDir);
const source = readFileSync(sourcePath, 'utf8');
const transpiled = ts.transpileModule(source, {
  compilerOptions: {
    target: ts.ScriptTarget.ES2020,
    module: ts.ModuleKind.ES2020
  },
  fileName: 'LaunchOptions.mjs'
}).outputText;
const work = mkdtempSync(path.join(tmpdir(), 'winetong-launch-options-'));
let failed = 0;
let checks = 0;

function check(name, actual, expected) {
  checks += 1;
  if (actual !== expected) {
    failed += 1;
    console.error('FAIL ' + name + ': got ' + actual + ' want ' + expected);
  } else {
    console.log('ok ' + name);
  }
}

try {
  const outFile = path.join(work, 'LaunchOptions.mjs');
  writeFileSync(outFile, transpiled);
  const options = await import(pathToFileURL(outFile).href);

  check('the open-directory bit mirrors wine_ctl.h', options.CTL_OPEN_DIRECTORY, 4);
  check('the Windows-version shift mirrors wine_ctl.h', options.CTL_WINDOWS_SHIFT, 8);

  check('a folder launch drops the caller\'s DXVK renderer',
    options.launchOptions(true, 0, 3), 4);
  check('a folder launch drops a Windows version too',
    options.launchOptions(true, 5, 2), 4);
  check('a program launch keeps the renderer',
    options.launchOptions(false, 0, 3), 3);
  check('a program launch keeps the Windows version',
    options.launchOptions(false, 5, 0), 5 << 8);
  check('a plain program launch stays zero',
    options.launchOptions(false, 0, 0), 0);

  if (failed > 0) {
    console.error(failed + ' of ' + checks + ' checks failed');
    process.exitCode = 1;
  } else {
    console.log(checks + ' checks passed');
  }
} finally {
  rmSync(work, { recursive: true, force: true });
}

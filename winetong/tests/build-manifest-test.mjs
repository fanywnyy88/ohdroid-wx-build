#!/usr/bin/env node
// Host-side check of WineTong's build manifest model (About-page manifest
// read).
//
// Runs the EXACT shipped source of
// entry/src/main/ets/service/BuildManifest.ets on the build host: the module
// imports nothing, so the script transpiles it with a TypeScript compiler,
// imports the result and asserts on it. Nothing here re-implements the
// parser; every case feeds manifest text into the shipped
// buildManifestFromText and checks the strict contract: the four recorded
// fields must match their shapes or the whole manifest is rejected (the app
// then shows the dev label and never infers a value), while unknown extra
// keys stay tolerated for forward compatibility.
//
// Usage (same mechanism as the other host tests):
//   WINETONG_TS_LIB=<typescript npm package dir> \
//     node winetong/tests/build-manifest-test.mjs
//
// WINETONG_TS_LIB points at a TypeScript npm package directory (this
// machine keeps one inside the HarmonyOS command-line tooling installs; it
// is not part of this repository, so no path is recorded here). Without it
// the script exits 2 and says so. Exit 0 = all assertions passed.
import { createRequire } from 'node:module';
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import path from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';

const scriptDir = path.dirname(fileURLToPath(import.meta.url));
const sourcePath = path.join(scriptDir, '..', 'entry', 'src', 'main', 'ets', 'service',
  'BuildManifest.ets');

const tsLibDir = process.env.WINETONG_TS_LIB;
if (!tsLibDir) {
  console.error('Set WINETONG_TS_LIB to a TypeScript npm package directory');
  console.error('(a directory whose package.json resolves lib/typescript.js).');
  process.exit(2);
}
const require = createRequire(import.meta.url);
let ts;
try {
  ts = require(tsLibDir);
} catch (error) {
  console.error('Cannot load a TypeScript compiler from WINETONG_TS_LIB=' + tsLibDir +
    ': ' + error.message);
  process.exit(2);
}

const source = readFileSync(sourcePath, 'utf8');
const transpiled = ts.transpileModule(source, {
  compilerOptions: {
    target: ts.ScriptTarget.ES2020,
    module: ts.ModuleKind.ES2020
  },
  fileName: 'BuildManifest.mjs'
}).outputText;

const work = mkdtempSync(path.join(tmpdir(), 'winetong-build-manifest-'));
let failed = 0;
let checks = 0;
try {
  const outFile = path.join(work, 'BuildManifest.mjs');
  writeFileSync(outFile, transpiled);
  const model = await import(pathToFileURL(outFile).href);

  function check(label, actual, expected) {
    checks += 1;
    if (actual === expected) {
      console.log('ok ' + label);
      return;
    }
    failed += 1;
    console.error('FAIL ' + label + ': got ' + JSON.stringify(actual) +
      ' want ' + JSON.stringify(expected));
  }

  function rejects(label, text) {
    check(label, model.buildManifestFromText(text), null);
  }

  const canonical = '{\n' +
    '  "engine": "gadget",\n' +
    '  "ubuntu_series": "26.04",\n' +
    '  "media_sha256_16": "71bfb8a8448322c5",\n' +
    '  "worker": "t1-cleanup"\n' +
    '}\n';

  // ---- canonical manifest ---------------------------------------------------

  const manifest = model.buildManifestFromText(canonical);
  check('canonical manifest parses', manifest !== null, true);
  check('engine is read verbatim', manifest && manifest.engine, 'gadget');
  check('ubuntu_series is read verbatim', manifest && manifest.ubuntu_series, '26.04');
  check('media_sha256_16 is read verbatim', manifest && manifest.media_sha256_16,
    '71bfb8a8448322c5');
  check('worker tag is read verbatim', manifest && manifest.worker, 't1-cleanup');

  const fex = canonical.replace('"engine": "gadget"', '"engine": "fex"');
  check('fex engine accepted', model.buildManifestFromText(fex)?.engine, 'fex');

  // ---- strict rejection -----------------------------------------------------

  rejects('non-JSON text rejected', 'not json at all');
  rejects('JSON null rejected', 'null');
  rejects('JSON array rejected', '["gadget"]');
  rejects('JSON number rejected', '1');

  const field = (name, value) => {
    const parsed = JSON.parse(canonical);
    parsed[name] = value;
    return JSON.stringify(parsed);
  };
  rejects('missing engine rejected', field('engine', undefined));
  rejects('non-string engine rejected', field('engine', 1));
  rejects('unknown engine rejected', field('engine', 'Gadget'));
  rejects('empty engine rejected', field('engine', ''));
  rejects('point-release series rejected', field('ubuntu_series', '26.04.1'));
  rejects('unpadded series rejected', field('ubuntu_series', '6.04'));
  rejects('codename series rejected', field('ubuntu_series', 'resolute'));
  rejects('missing series rejected', field('ubuntu_series', undefined));
  rejects('long sha rejected', field('media_sha256_16', '71bfb8a8448322c55'));
  rejects('short sha rejected', field('media_sha256_16', '71bfb8a8448322c'));
  rejects('uppercase sha rejected', field('media_sha256_16', '71BFB8A8448322C5'));
  rejects('non-hex sha rejected', field('media_sha256_16', 'zzzzzzzzzzzzzzzz'));
  rejects('missing sha rejected', field('media_sha256_16', undefined));
  rejects('worker with space rejected', field('worker', 't1 cleanup'));
  rejects('overlong worker tag rejected', field('worker', 'x'.repeat(65)));
  rejects('missing worker rejected', field('worker', undefined));

  // Partial manifests: any missing known field rejects the whole manifest.
  const minimal = (keys) => JSON.stringify(Object.fromEntries(
    Object.entries(JSON.parse(canonical)).filter(([k]) => keys.includes(k))));
  rejects('engine-only manifest rejected', minimal(['engine']));
  rejects('series-only manifest rejected', minimal(['ubuntu_series']));
  rejects('sha-only manifest rejected', minimal(['media_sha256_16']));
  rejects('worker-only manifest rejected', minimal(['worker']));

  // ---- forward compatibility ------------------------------------------------

  const extended = JSON.parse(canonical);
  extended.build_host = 'somewhere';
  const extendedText = JSON.stringify(extended);
  check('extra unknown keys tolerated',
    model.buildManifestFromText(extendedText)?.ubuntu_series, '26.04');
  const extendedManifest = model.buildManifestFromText(extendedText);
  check('manifest with extra keys still carries the four known fields',
    extendedManifest !== null && extendedManifest.engine === 'gadget' &&
    extendedManifest.media_sha256_16 === '71bfb8a8448322c5' &&
    extendedManifest.worker === 't1-cleanup', true);

  // ---- boundary sizes -------------------------------------------------------

  check('64-char worker tag accepted',
    model.buildManifestFromText(field('worker', 'x'.repeat(64)))?.worker, 'x'.repeat(64));
  check('1-char worker tag accepted', model.buildManifestFromText(field('worker', 'w'))?.worker, 'w');
  check('worker tag charset accepted',
    model.buildManifestFromText(field('worker', 'product.worker_2-a'))?.worker,
    'product.worker_2-a');

  console.log(`${checks - failed}/${checks} checks passed`);
  if (failed > 0) {
    process.exitCode = 1;
  }
} finally {
  rmSync(work, { recursive: true, force: true });
}

#!/usr/bin/env node
// Host-side check of the pure pointer click timeline.
//
// Transpiles the shipped entry/src/main/ets/service/PointerTimeline.ets and
// asserts the exact button edges the scheduler will execute. Mouse-device
// edges carry no coordinates; direct-touch edges carry the absolute point.
// The guest can batch reports, so the double-click gap and coordinate reuse
// are part of the contract, not cosmetic timing.
//
// Usage:
//   WINETONG_TS_LIB=<typescript npm package dir> \
//     node winetong/tests/pointer-timeline-test.mjs
import { createRequire } from 'node:module';
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import path from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';

const scriptDir = path.dirname(fileURLToPath(import.meta.url));
const sourcePath = path.join(scriptDir, '..', 'entry', 'src', 'main', 'ets', 'service',
  'PointerTimeline.ets');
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
  fileName: 'PointerTimeline.mjs'
}).outputText;
const work = mkdtempSync(path.join(tmpdir(), 'winetong-pointer-timeline-'));
let failed = 0;
let checks = 0;

function check(name, actual, expected) {
  checks += 1;
  if (JSON.stringify(actual) !== JSON.stringify(expected)) {
    failed += 1;
    console.error('FAIL ' + name + ': got ' + JSON.stringify(actual) +
      ' want ' + JSON.stringify(expected));
  } else {
    console.log('ok ' + name);
  }
}

function edges(actions) {
  return actions.map((action) => [action.at, action.down, action.button, action.x, action.y]);
}

try {
  const outFile = path.join(work, 'PointerTimeline.mjs');
  writeFileSync(outFile, transpiled);
  const plan = await import(pathToFileURL(outFile).href);

  check('click hold is the documented 120 ms', plan.POINTER_CLICK_HOLD_MS, 120);
  check('tap confirm is the double-tap arm window', plan.POINTER_TAP_CONFIRM_MS, 400);
  check('inter-click gap is the documented 100 ms', plan.POINTER_DOUBLE_CLICK_GAP_MS, 100);

  check('a mouse single click presses then releases after the hold',
    edges(plan.singleClick(1000, 0)), [
      [1000, true, 0, 0, 0],
      [1120, false, 0, 0, 0]
    ]);

  check('a pending mouse tap waits the confirm window',
    edges(plan.pendingSingleClick(1000)), [
      [1400, true, 0, 0, 0],
      [1520, false, 0, 0, 0]
    ]);

  check('a first mouse click can be a right click',
    edges(plan.singleClick(1000, 1)), [
      [1000, true, 1, 0, 0],
      [1120, false, 1, 0, 0]
    ]);

  check('a completed mouse double click keeps both presses on one pointer',
    edges(plan.doubleClickPair(2000)), [
      [2000, true, 0, 0, 0],
      [2120, false, 0, 0, 0],
      [2220, true, 0, 0, 0],
      [2340, false, 0, 0, 0]
    ]);

  check('the closing mouse click waits for the first release plus the gap',
    edges(plan.secondClickActions(2100, 2050)), [
      [2150, true, 0, 0, 0],
      [2270, false, 0, 0, 0]
    ]);

  check('the closing mouse click never precedes the second tap lift',
    edges(plan.secondClickActions(2300, 2050)), [
      [2300, true, 0, 0, 0],
      [2420, false, 0, 0, 0]
    ]);

  check('a delayed first release pushes the closing click past the gap',
    edges(plan.secondClickActions(2150, 2100)), [
      [2200, true, 0, 0, 0],
      [2320, false, 0, 0, 0]
    ]);

  check('a direct-touch click anchors the pointer before the button',
    edges(plan.touchClick(1000, 10, 20, 0)), [
      [1000, true, 0, 10, 20],
      [1120, false, 0, 10, 20]
    ]);

  check('a direct-touch right click keeps its point',
    edges(plan.touchClick(1000, 30, 40, 1)), [
      [1000, true, 1, 30, 40],
      [1120, false, 1, 30, 40]
    ]);

  console.log(failed === 0 ? 'ALL PASS (' + checks + ' checks)' :
    'FAILED ' + failed + ' of ' + checks);
  process.exit(failed === 0 ? 0 : 1);
} finally {
  rmSync(work, { recursive: true, force: true });
}

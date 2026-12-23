#!/usr/bin/env node
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { createRequire } from 'node:module';

if (!process.env.WINETONG_TS_LIB) {
  console.error('Set WINETONG_TS_LIB to a TypeScript npm package directory');
  process.exit(2);
}
const ts = createRequire(import.meta.url)(process.env.WINETONG_TS_LIB);
const source = readFileSync(new URL('../entry/src/main/ets/service/DesktopGeometry.ets', import.meta.url), 'utf8');
const build = ts.transpileModule(source, {
  compilerOptions: { target: ts.ScriptTarget.ES2020, module: ts.ModuleKind.ESNext }
});
const { landscapeDesktopSize, fitDesktopSize, horizontalCornerInsets } = await import(
  'data:text/javascript;base64,' + Buffer.from(build.outputText).toString('base64')
);

const phoneDesktop = { width: 2400, height: 1080 };
assert.deepEqual(landscapeDesktopSize(1080, 2400), phoneDesktop);
assert.deepEqual(landscapeDesktopSize(2400, 1080), phoneDesktop);
assert.deepEqual(landscapeDesktopSize(1683, 2800), { width: 2800, height: 1683 });
assert.deepEqual(landscapeDesktopSize(2800, 1840), { width: 2800, height: 1840 });
assert.deepEqual(landscapeDesktopSize(1024, 1024), { width: 1024, height: 768 });
assert.deepEqual(landscapeDesktopSize(2160, 5120), { width: 4096, height: 1728 });
assert.deepEqual(landscapeDesktopSize(0, 0), { width: 640, height: 480 });
// Low-resolution mode halves the automatic desktop size.
assert.deepEqual(landscapeDesktopSize(2800, 1840, false), { width: 1400, height: 920 });
assert.deepEqual(landscapeDesktopSize(1080, 2400, false), { width: 1200, height: 540 });

assert.deepEqual(horizontalCornerInsets([
  { type: 0, x: 40, radius: 40 },
  { type: 1, x: 2760, radius: 40 },
  { type: 2, x: 2760, radius: 40 },
  { type: 3, x: 40, radius: 40 }
], 2800, 2), { left: 42, right: 42 });
assert.deepEqual(horizontalCornerInsets([
  { type: 0, x: 30, radius: 30 },
  { type: 1, x: 2780, radius: 20 },
  { type: 2, x: 2775, radius: 25 },
  { type: 3, x: 40, radius: 40 }
], 2800), { left: 40, right: 25 });
assert.deepEqual(horizontalCornerInsets([], 2800, 2), { left: 0, right: 0 });

const aspect = phoneDesktop.width / phoneDesktop.height;
assert.deepEqual(fitDesktopSize({ width: 360, height: 800 }, aspect), { width: 360, height: 162 });
assert.deepEqual(fitDesktopSize({ width: 800, height: 360 }, aspect), { width: 800, height: 360 });
assert.deepEqual(fitDesktopSize({ width: 600, height: 270 }, aspect), { width: 600, height: 270 });
assert.deepEqual(fitDesktopSize({ width: 1000, height: 270 }, aspect), { width: 600, height: 270 });
console.log('WineTong landscape launch and viewport fitting passed');

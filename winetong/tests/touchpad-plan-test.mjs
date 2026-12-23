#!/usr/bin/env node
// Host-side check of WineTong's touchpad gesture plan (Task M2-4).
//
// Runs the EXACT shipped source of entry/src/main/ets/service/TouchpadPlan.ets
// on the build host: the module imports nothing, so the script transpiles it
// with a TypeScript compiler, imports the result and asserts on it. Nothing
// here re-implements the plan; every case feeds gesture deltas, hold times
// and travel distances into the shipped functions and checks the emitted
// input plan, including the sign conventions the guest depends on.
//
// Usage (same mechanism as the other host tests):
//   WINETONG_TS_LIB=<typescript npm package dir> \
//     node winetong/tests/touchpad-plan-test.mjs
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
  'TouchpadPlan.ets');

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
  fileName: 'TouchpadPlan.mjs'
}).outputText;

const work = mkdtempSync(path.join(tmpdir(), 'winetong-touchpad-plan-'));
let failed = 0;
let checks = 0;
try {
  const outFile = path.join(work, 'TouchpadPlan.mjs');
  writeFileSync(outFile, transpiled);
  const plan = await import(pathToFileURL(outFile).href);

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

  function deep(label, actual, expected) {
    check(label, JSON.stringify(actual), JSON.stringify(expected));
  }

  // ---- constants ------------------------------------------------------------

  check('the product sensitivity scales every speed option by 1.5',
    plan.TOUCHPAD_SENSITIVITY, 1.5);
  check('long-press window matches the reference 500 ms',
    plan.TOUCHPAD_LONG_PRESS_MS, 500);
  check('tap slop is the documented 8 vp', plan.TOUCHPAD_TAP_SLOP_VP, 8);
  check('double-click window is the documented 500 ms',
    plan.TOUCHPAD_DOUBLE_CLICK_MS, 500);
  check('drag start threshold is the documented 16 vp',
    plan.TOUCHPAD_DRAG_START_VP, 16);
  check('drag starts beyond the tap slop',
    plan.TOUCHPAD_DRAG_START_VP > plan.TOUCHPAD_TAP_SLOP_VP, true);
  check('double-click distance is the documented 30 px',
    plan.TOUCHPAD_DOUBLE_TAP_DIST_PX, 30);
  check('double-click arm distance is the documented 60 px',
    plan.TOUCHPAD_DOUBLE_TAP_ARM_DIST_PX, 60);
  check('wheel step is the documented 12 vp', plan.TOUCHPAD_SCROLL_STEP_VP, 12);
  check('two-finger tap threshold is the documented 6 vp',
    plan.TOUCHPAD_TWO_FINGER_TAP_VP, 6);

  // ---- host-to-guest pointer scale ------------------------------------------

  check('2800 px desktop fitted into 1120 vp scales 2.5x',
    plan.hostToGuestPointerScale(2800, 1120), 2.5);
  check('a 1:1 surface stays unscaled', plan.hostToGuestPointerScale(800, 800), 1);
  check('missing desktop measurement falls back to 1:1',
    plan.hostToGuestPointerScale(0, 1120), 1);
  check('missing surface measurement falls back to 1:1',
    plan.hostToGuestPointerScale(2800, 0), 1);

  // ---- mapTouchToGuest (direct-touch absolute mapping) ----------------------

  deep('the center of the fitted surface is the guest center',
    plan.mapTouchToGuest(560, 368, 1120, 736, 2800, 1840), { x: 1400, y: 920 });

  deep('the top-left corner maps to the guest origin',
    plan.mapTouchToGuest(0, 0, 1120, 736, 2800, 1840), { x: 0, y: 0 });

  deep('a touch past the fitted surface clamps to the last guest pixel',
    plan.mapTouchToGuest(2000, 2000, 1120, 736, 2800, 1840), { x: 2799, y: 1839 });

  deep('a missing surface extent falls back to the origin',
    plan.mapTouchToGuest(10, 10, 0, 0, 2800, 1840), { x: 0, y: 0 });

  check('the default touchpad speed is the neutral 1.0x option',
    plan.DEFAULT_TOUCHPAD_SPEED, 1.0);
  check('a legacy setting without speed retains the default', plan.normalizeTouchpadSpeed(undefined), 1.0);
  check('speed is bounded to the settings slider', plan.normalizeTouchpadSpeed(10), 2);
  check('the neutral option applies the 1.5x product sensitivity',
    plan.touchpadPointerScale(1.0, 2.5), 3.75);
  check('the slowest option also gains the 1.5x sensitivity',
    plan.touchpadPointerScale(0.5, 2.5), 1.875);
  check('the fastest option also gains the 1.5x sensitivity',
    plan.touchpadPointerScale(2.0, 2.5), 7.5);
  check('an out-of-range speed is normalized before scaling',
    plan.touchpadPointerScale(10, 2.5), 7.5);

  // ---- planPadScroll (stepsX/stepsY are the two InputAction.Wheel arguments)

  deep('one full vertical step of drag emits one detent',
    plan.planPadScroll(0, 0, 0, 12), { stepsX: 0, stepsY: 1, accX: 0, accY: 0 });

  deep('drag below the step length only accumulates',
    plan.planPadScroll(0, 0, 0, 6), { stepsX: 0, stepsY: 0, accX: 0, accY: 6 });

  deep('the remainder crosses the step boundary with the next drag',
    plan.planPadScroll(0, 6, 0, 6), { stepsX: 0, stepsY: 1, accX: 0, accY: 0 });

  deep('a large drag emits multiple detents at once and keeps the rest',
    plan.planPadScroll(0, 0, 0, 30), { stepsX: 0, stepsY: 2, accX: 0, accY: 6 });

  deep('fingers up yield negative detents (content follows fingers)',
    plan.planPadScroll(0, 0, 0, -12), { stepsX: 0, stepsY: -1, accX: 0, accY: 0 });

  deep('negative remainder stays negative across steps',
    plan.planPadScroll(0, -10, 0, -5), { stepsX: 0, stepsY: -1, accX: 0, accY: -3 });

  deep('zero drag keeps the remainder still',
    plan.planPadScroll(0, 4, 0, 0), { stepsX: 0, stepsY: 0, accX: 0, accY: 4 });

  deep('a full horizontal step emits a horizontal detent',
    plan.planPadScroll(0, 0, 12, 0), { stepsX: 1, stepsY: 0, accX: 0, accY: 0 });

  deep('fingers left yield negative horizontal detents',
    plan.planPadScroll(0, 0, -12, 0), { stepsX: -1, stepsY: 0, accX: 0, accY: 0 });

  deep('both axes accumulate and emit independently',
    plan.planPadScroll(0, 0, -12, 24), { stepsX: -1, stepsY: 2, accX: 0, accY: 0 });

  deep('a horizontal remainder crosses into the next detent',
    plan.planPadScroll(6, 0, 6, 0), { stepsX: 1, stepsY: 0, accX: 0, accY: 0 });

  // ---- planPadTap (returns InputAction.Button indices: 0 left, 1 right,
  // ---- -1 no click; the session maps them to BTN_LEFT/BTN_RIGHT/BTN_MIDDLE)

  check('a short stationary lift is a left click', plan.planPadTap(100, 0), 0);
  check('a long stationary lift is a right click', plan.planPadTap(600, 0), 1);
  check('exactly the long-press window counts as a right click',
    plan.planPadTap(500, 0), 1);
  check('exactly one ms short of the window is still a left click',
    plan.planPadTap(499, 0), 0);
  check('travel at the slop threshold makes the lift a drag, not a click',
    plan.planPadTap(600, plan.TOUCHPAD_TAP_SLOP_VP), -1);
  check('travel beyond the slop threshold makes the lift a drag',
    plan.planPadTap(100, plan.TOUCHPAD_TAP_SLOP_VP + 0.1), -1);
  check('travel just under the slop keeps the short tap',
    plan.planPadTap(100, plan.TOUCHPAD_TAP_SLOP_VP - 0.1), 0);
  check('a long hold that travelled still clicks nothing',
    plan.planPadTap(2000, 10), -1);

  // ---- planPadDragArm (double-tap-and-hold arms the drag; the component
  // ---- presses the left button only after the finger crosses the tap slop)

  check('double-tap window matches the reference 400 ms',
    plan.TOUCHPAD_DOUBLE_TAP_MS, 400);
  check('a Down within the window arms the drag',
    plan.planPadDragArm(1000, 1200), true);
  check('a Down just inside the window arms the drag',
    plan.planPadDragArm(1000, 1399), true);
  check('a Down at the window boundary does not arm',
    plan.planPadDragArm(1000, 1400), false);
  check('a Down after the window does not arm',
    plan.planPadDragArm(1000, 1401), false);
  check('no previous tap never arms', plan.planPadDragArm(0, 100), false);

  // ---- planPadTapNear (a moved cursor starts a new tap sequence) ------------

  check('the same position is within the tap distance',
    plan.planPadTapNear(100, 100, 100, 100, plan.TOUCHPAD_DOUBLE_TAP_DIST_PX), true);
  check('small drift stays within the tap distance',
    plan.planPadTapNear(110, 110, 100, 100, plan.TOUCHPAD_DOUBLE_TAP_DIST_PX), true);
  check('drift just under the limit is within the tap distance',
    plan.planPadTapNear(129, 100, 100, 100, plan.TOUCHPAD_DOUBLE_TAP_DIST_PX), true);
  check('drift at the limit starts a new tap sequence',
    plan.planPadTapNear(130, 100, 100, 100, plan.TOUCHPAD_DOUBLE_TAP_DIST_PX), false);
  check('a cursor move across the arm limit starts a new sequence',
    plan.planPadTapNear(161, 100, 100, 100,
      plan.TOUCHPAD_DOUBLE_TAP_ARM_DIST_PX), false);
  check('the distance is measured in both directions',
    plan.planPadTapNear(90, 90, 100, 100, plan.TOUCHPAD_DOUBLE_TAP_DIST_PX), true);

  // ---- planPadTwoFingerTap (same index convention) --------------------------

  check('a still two-finger lift is a right click', plan.planPadTwoFingerTap(2, false), 1);
  check('a two-finger lift with residual just under the threshold is a right click',
    plan.planPadTwoFingerTap(5.9, false), 1);
  check('a two-finger lift with residual at the threshold clicks nothing',
    plan.planPadTwoFingerTap(6, false), -1);
  check('a two-finger lift after scrolling clicked nothing',
    plan.planPadTwoFingerTap(2, true), -1);
  check('a wiggle past the tap threshold without a fired detent clicks nothing',
    plan.planPadTwoFingerTap(11, false), -1);

  console.log(failed === 0 ? 'ALL PASS (' + checks + ' checks)' :
    'FAILED ' + failed + ' of ' + checks);
  process.exit(failed === 0 ? 0 : 1);
} finally {
  rmSync(work, { recursive: true, force: true });
}

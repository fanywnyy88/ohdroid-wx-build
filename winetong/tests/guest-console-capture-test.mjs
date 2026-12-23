#!/usr/bin/env node
// Host-side check of WineTong's guest console capture core (session split).
//
// Runs the EXACT shipped source of
// entry/src/main/ets/service/GuestConsoleCapture.ets on the build host: the
// module imports nothing, so the script transpiles it with a TypeScript
// compiler, imports the result and asserts on it. Nothing here re-implements
// the capture; every case feeds console chunks through the shipped fold
// window / bounded log tail / marker logic the way SessionController's
// update() does (combine → detect → append → advance) and checks the result.
// The covered cases are the text-protocol fragile spot the architecture
// audit flagged: markers split across the chunk boundary, markers sitting on
// the fold-window edge, several markers in one chunk, case-sensitive
// matching and the hilog forward slice cap.
//
// Usage (same mechanism as the other host suites):
//   WINETONG_TS_LIB=<typescript npm package dir> \
//     node winetong/tests/guest-console-capture-test.mjs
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
  'GuestConsoleCapture.ets');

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
  fileName: 'GuestConsoleCapture.mjs'
}).outputText;

const work = mkdtempSync(path.join(tmpdir(), 'winetong-console-capture-'));
let failed = 0;
let checks = 0;
try {
  const outFile = path.join(work, 'GuestConsoleCapture.mjs');
  writeFileSync(outFile, transpiled);
  const capture = await import(pathToFileURL(outFile).href);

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

  // The controller's per-chunk sequence, verbatim: fold the carried window
  // with the fresh chunk, append the chunk to the bounded log tail, then
  // carry the last 48 chars into the next tick. Returns the folded report
  // the marker scan runs on.
  function tick(cap, chunk) {
    const report = cap.combineReport(chunk);
    cap.appendGuestLog(chunk);
    cap.advanceTail(report);
    return report;
  }

  // ---- shipped marker spellings (the text protocol) -------------------------

  check('marker: READY spelling', capture.MARKER_READY, 'WINETONG_READY');
  check('marker: SESSION_ENDED spelling', capture.MARKER_SESSION_ENDED, 'WINETONG_SESSION_ENDED');
  check('marker: HOSTFS_MOUNT_FAILED spelling', capture.MARKER_HOSTFS_MOUNT_FAILED,
    'WINETONG_HOSTFS_MOUNT_FAILED');
  check('marker: HOSTFS_WINE_IO_COMPLETE spelling', capture.MARKER_HOSTFS_IO_COMPLETE,
    'WINETONG_HOSTFS_WINE_IO_COMPLETE');
  check('marker: PE32PLUS_PE32_IO_OK spelling', capture.MARKER_PE32PLUS_PE32_IO_OK,
    'WINETONG_PE32PLUS_PE32_IO_OK');

  // ---- fresh instance folds with an empty window ----------------------------

  const fresh = new capture.GuestConsoleCapture();
  check('fold: fresh window adds no residue', fresh.combineReport('boot line\n'), 'boot line\n');
  check('log: fresh export is empty', fresh.guestLogText(), '');

  // ---- marker split across the chunk boundary --------------------------------

  {
    const cap = new capture.GuestConsoleCapture();
    const r1 = tick(cap, 'early boot output\nWINETONG_RE');
    check('split: head-only fold does not match yet', r1.includes(capture.MARKER_READY), false);
    const r2 = tick(cap, 'ADY and the boot goes on\n');
    check('split: folded head+tail matches', r2.includes(capture.MARKER_READY), true);
    // The detection window is the mechanism: with 100 chars of context before
    // the split head, the head survives the 48-char tail and still reassembles.
    const cap2 = new capture.GuestConsoleCapture();
    const longContext = 'x'.repeat(100) + 'WINETONG_HOSTFS_WINE_IO';
    tick(cap2, longContext);
    const r3 = tick(cap2, '_COMPLETE\n');
    check('split: marker reassembles past window trimming', r3.includes(capture.MARKER_HOSTFS_IO_COMPLETE),
      true);
  }

  // ---- marker at the fold-window edge ----------------------------------------

  {
    const cap = new capture.GuestConsoleCapture();
    // 34 filler chars + the 22-char SESSION_ENDED marker: the folded report is
    // 56 chars, so the marker sits exactly on the leading edge of the next
    // 48-char window.
    const r1 = tick(cap, 'x'.repeat(34) + capture.MARKER_SESSION_ENDED);
    check('edge: marker in its own fold', r1.includes(capture.MARKER_SESSION_ENDED), true);
    // The marker fully survives the window trim, so the NEXT tick re-detects
    // it — the stale-marker hazard that makes startIfNeeded reset the window.
    const r2 = tick(cap, 'quiet shutdown tail\n');
    check('edge: marker survives the window trim into the next fold',
      r2.includes(capture.MARKER_SESSION_ENDED), true);
    cap.resetTail();
    const r3 = tick(cap, 'retry attempt boots clean\n');
    check('edge: resetTail clears the stale marker', r3.includes(capture.MARKER_SESSION_ENDED), false);
  }

  // ---- several markers in one chunk ------------------------------------------

  {
    const cap = new capture.GuestConsoleCapture();
    const chunk = 'probe\n' + capture.MARKER_READY + '\nmid line\n' +
      capture.MARKER_PE32PLUS_PE32_IO_OK + '\nend\n' + capture.MARKER_HOSTFS_MOUNT_FAILED + '\n';
    const r1 = tick(cap, chunk);
    check('multi: READY seen', r1.includes(capture.MARKER_READY), true);
    check('multi: PE32PLUS_PE32_IO_OK seen', r1.includes(capture.MARKER_PE32PLUS_PE32_IO_OK), true);
    check('multi: HOSTFS_MOUNT_FAILED seen', r1.includes(capture.MARKER_HOSTFS_MOUNT_FAILED), true);
    check('multi: order preserved in the fold',
      r1.indexOf(capture.MARKER_READY) < r1.indexOf(capture.MARKER_PE32PLUS_PE32_IO_OK), true);
  }

  // ---- case sensitivity --------------------------------------------------------

  {
    const cap = new capture.GuestConsoleCapture();
    const r1 = tick(cap, 'lowercase winetong_ready only\n');
    check('case: lowercase marker does not match', r1.includes(capture.MARKER_READY), false);
    const r1b = tick(cap, 'mixed-case Winetong_Ready only\n');
    check('case: mixed-case marker does not match', r1b.includes(capture.MARKER_READY), false);
    const r2 = tick(cap, 'guest prints WINE-10.0 (Ubuntu 10.0~repack-12ubuntu1)\n');
    check('case: uppercase WINE- does not match the report pattern',
      capture.matchWineReport(r2), '');
  }

  // ---- fold window geometry -----------------------------------------------------

  {
    const cap = new capture.GuestConsoleCapture();
    const r1 = tick(cap, 'a'.repeat(200));
    const r2 = tick(cap, 'b'.repeat(10));
    check('window: fold carries exactly the last 48 chars plus the fresh chunk',
      r2, 'a'.repeat(48) + 'b'.repeat(10));
    check('window: 200-char report produced the same fold tail', r1, 'a'.repeat(200));
    const cap2 = new capture.GuestConsoleCapture();
    const s1 = tick(cap2, 'short');
    check('window: report shorter than the window is kept whole', s1, 'short');
    const s2 = tick(cap2, ' next');
    check('window: short tail still folds forward', s2, 'short next');
  }

  // ---- hilog forward slice cap ---------------------------------------------------

  check('forward: short text unchanged', capture.forwardSlice('boot\n'), 'boot\n');
  check('forward: empty text stays empty', capture.forwardSlice(''), '');
  {
    const exact = 'z'.repeat(2048);
    check('forward: exactly 2048 chars unchanged', capture.forwardSlice(exact), exact);
    check('forward: 2049th char dropped', capture.forwardSlice(exact + 'Q'), exact);
    const long = 'y'.repeat(4096);
    check('forward: longer text truncates to 2048', capture.forwardSlice(long), 'y'.repeat(2048));
  }

  // ---- `wine --version` report matching ------------------------------------------

  {
    const cap = new capture.GuestConsoleCapture();
    const line = 'wine-10.0 (Ubuntu 10.0~repack-12ubuntu1)';
    const r1 = tick(cap, 'some prefix\n' + line + '\nmore output\n');
    check('report: full packaging line matched', capture.matchWineReport(r1), line);
    const cap2 = new capture.GuestConsoleCapture();
    const r2 = tick(cap2, 'bare version wine-10.0 without distro\n');
    check('report: bare token matched without the distro group',
      capture.matchWineReport(r2), 'wine-10.0');
    check('report: no match stays empty', capture.matchWineReport('no version line here'), '');
    check('report: dash without digit does not match',
      capture.matchWineReport('prefix-wine- over'), '');
    check('report: first match wins',
      capture.matchWineReport('wine-9.0 first wine-11.0 second'), 'wine-9.0');
    // Version token split before any digit: no early match, the reassembled
    // fold matches whole.
    const cap3 = new capture.GuestConsoleCapture();
    const r3 = tick(cap3, 'guest reports its wine-');
    check('report: dangling wine- does not match', capture.matchWineReport(r3), '');
    const r4 = tick(cap3, '10.0 (Debian 10.0~repack)\n');
    check('report: split token reassembles across the boundary',
      capture.matchWineReport(r4), 'wine-10.0 (Debian 10.0~repack)');
    // Version token split AFTER a digit: today's first-match-per-tick capture
    // takes the truncated token and keeps it (sticky). This documents the
    // existing boundary semantics, not a desired outcome.
    const cap4 = new capture.GuestConsoleCapture();
    const r5 = tick(cap4, 'guest reports its wine-1');
    check('report: mid-token split captures the truncated token (current semantics)',
      capture.matchWineReport(r5), 'wine-1');
    const cap5 = new capture.GuestConsoleCapture();
    const r6 = tick(cap5, 'clean\n');
    check('report: fresh capture of a clean fold stays empty', capture.matchWineReport(r6), '');
  }

  // ---- bounded guest log tail ------------------------------------------------------

  {
    const cap = new capture.GuestConsoleCapture();
    tick(cap, 'one\n');
    tick(cap, 'two\n');
    tick(cap, 'three\n');
    check('log: chunks join oldest first', cap.guestLogText(), 'one\ntwo\nthree\n');
  }
  {
    // 256 * 1024 cap (module-private constant); three 100K chunks trim the
    // oldest until the retained text fits.
    const cap = new capture.GuestConsoleCapture();
    const big = (tag) => tag.repeat(100 * 1024);
    const a = big('a');
    const b = big('b');
    const c = big('c');
    tick(cap, a);
    tick(cap, b);
    check('log: 200K under the cap keeps everything', cap.guestLogText(), a + b);
    tick(cap, c);
    check('log: 300K trims the oldest chunk', cap.guestLogText(), b + c);
    check('log: trimmed text fits the cap again', (b + c).length <= 256 * 1024, true);
  }
  {
    const cap = new capture.GuestConsoleCapture();
    const huge = 'h'.repeat(300 * 1024);
    tick(cap, huge);
    check('log: single oversized chunk is never dropped', cap.guestLogText(), huge);
    const cap2 = new capture.GuestConsoleCapture();
    const half = 'm'.repeat(128 * 1024);
    tick(cap2, half);
    tick(cap2, half);
    check('log: exactly at the cap trims nothing', cap2.guestLogText(), half + half);
    const cap3 = new capture.GuestConsoleCapture();
    const q = 'q'.repeat(200 * 1024);
    tick(cap3, q);
    tick(cap3, q);
    check('log: 400K trims down to one chunk worth', cap3.guestLogText(), q);
  }
  {
    const cap = new capture.GuestConsoleCapture();
    // The export tail intentionally survives retries: resetTail touches the
    // fold window only.
    tick(cap, 'failure diag\n');
    cap.resetTail();
    check('log: resetTail keeps the export tail', cap.guestLogText(), 'failure diag\n');
    check('log: fresh fold after reset', cap.combineReport('retry\n'), 'retry\n');
  }

  // ---- window + capture interplay across many ticks ---------------------------------

  {
    const cap = new capture.GuestConsoleCapture();
    let seen = 0;
    for (let i = 0; i < 50; i++) {
      const r = tick(cap, 'noise line ' + i + '\n');
      if (r.includes(capture.MARKER_READY)) seen += 1;
    }
    check('stress: marker-free stream never matches', seen, 0);
    const r = tick(cap, 'boot done ' + capture.MARKER_READY + '\n');
    check('stress: marker detected in a late chunk', r.includes(capture.MARKER_READY), true);
  }
} finally {
  rmSync(work, { recursive: true, force: true });
}

console.log(checks + ' checks, ' + failed + ' failed');
process.exit(failed === 0 ? 0 : 1);

#!/usr/bin/env node
// Host-side check of WineTong's theme token system (Task UI-1a).
//
// Two layers, one script:
// 1. The EXACT shipped pure rules of entry/src/main/ets/service/ThemePlan.ets
//    run on the build host: the module imports nothing, so the script
//    transpiles it with a TypeScript compiler, imports the result and
//    asserts on it. Nothing here re-implements the rules; the three-mode
//    decision (follow system / pinned light / pinned dark) and the tolerant
//    adoption of the stored pinned choice are fed real setting pairs.
// 2. The resource contracts the three-mode mechanism stands on: the base
//    (light) and the dark color sets must carry the same semantic
//    vocabulary with dark values that actually differ (otherwise the
//    "follow system / light / dark" choice would have no visible effect,
//    the gap the survey flagged), the legacy drifted token names must be
//    gone from both the resources and the view sources, the font ladder
//    must sit inside its 10-22fp range, and the base/zh_CN string key sets
//    must stay aligned.
//
// Usage (same mechanism as the other host tests):
//   WINETONG_TS_LIB=<typescript npm package dir> \
//     node winetong/tests/theme-plan-test.mjs
//
// WINETONG_TS_LIB points at a TypeScript npm package directory (this
// machine keeps one inside the HarmonyOS command-line tooling installs; it
// is not part of this repository, so no path is recorded here). Without it
// the script exits 2 and says so. Exit 0 = all assertions passed.
import { createRequire } from 'node:module';
import { mkdtempSync, readFileSync, readdirSync, rmSync, statSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import path from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';

const scriptDir = path.dirname(fileURLToPath(import.meta.url));
const sourcePath = path.join(scriptDir, '..', 'entry', 'src', 'main', 'ets', 'service',
  'ThemePlan.ets');
const resourcesDir = path.join(scriptDir, '..', 'entry', 'src', 'main', 'resources');
const etsDir = path.join(scriptDir, '..', 'entry', 'src', 'main', 'ets');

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

let failed = 0;
let checks = 0;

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

function readJson(relPath) {
  return JSON.parse(readFileSync(path.join(resourcesDir, relPath), 'utf8'));
}

// -- Part 1: the shipped ThemePlan rules ---------------------------------------

const source = readFileSync(sourcePath, 'utf8');
const transpiled = ts.transpileModule(source, {
  compilerOptions: {
    target: ts.ScriptTarget.ES2020,
    module: ts.ModuleKind.ES2020
  },
  fileName: 'ThemePlan.mjs'
}).outputText;

const work = mkdtempSync(path.join(tmpdir(), 'winetong-theme-plan-'));
try {
  const outFile = path.join(work, 'ThemePlan.mjs');
  writeFileSync(outFile, transpiled);
  const plan = await import(pathToFileURL(outFile).href);

  // adoptDarkPinned: only an explicit false means light; a missing field
  // (undefined, the pre-UI-1a schema-2 file) and a corrupted null keep dark.
  check('adopt: true stays dark', plan.adoptDarkPinned(true), true);
  check('adopt: false is light', plan.adoptDarkPinned(false), false);
  check('adopt: missing field keeps dark', plan.adoptDarkPinned(undefined), true);
  check('adopt: null keeps dark', plan.adoptDarkPinned(null), true);

  // modeFromSettings: follow wins; otherwise darkPinned picks the look.
  check('mode: follow system (dark pinned)', plan.modeFromSettings(true, true), 'system');
  check('mode: follow system (light pinned)', plan.modeFromSettings(true, false), 'system');
  check('mode: pinned dark', plan.modeFromSettings(false, true), 'dark');
  check('mode: pinned light', plan.modeFromSettings(false, false), 'light');

  // Every settings pair resolves into the named set ThemeService switches on.
  const combos = [[true, true], [true, false], [false, true], [false, false]];
  check('modes: every settings pair resolves into the named set',
    combos.every((pair) => ['system', 'light', 'dark'].includes(plan.modeFromSettings(pair[0],
      pair[1]))), true);
} finally {
  rmSync(work, { recursive: true, force: true });
}

// -- Part 2: the color token sets ----------------------------------------------

// The semantic vocabulary, once, in one place (structure follows the
// WineHua reference taxonomy; selected_background is WineTong's own
// addition for the selection surfaces the old nav_selected token served).
const SEMANTIC_TOKENS = [
  'window_background',
  'panel_background',
  'header_background',
  'card_background',
  'divider',
  'control_background',
  'selected_background',
  'overlay_background',
  'overlay_mask',
  'text_primary',
  'text_secondary',
  'text_tertiary',
  'text_disabled',
  'accent',
  'accent_background',
  'state_ok',
  'state_warn',
  'state_info',
  'danger',
  'action_primary',
  'action_danger',
  'action_warning',
  'shadow',
  'panel_border',
  'action_text'
];

// The retired drifted names (the survey's semantic-drift findings). None may
// survive in resources or view sources.
const LEGACY_TOKENS = [
  'nav_background',
  'nav_selected',
  'nav_text',
  'nav_text_active',
  'library_card',
  'library_favorite_accent',
  'library_invalid_accent'
];

const baseColors = readJson(path.join('base', 'element', 'color.json')).color;
const darkColors = readJson(path.join('dark', 'element', 'color.json')).color;
const baseNames = baseColors.map((c) => c.name);
const darkNames = darkColors.map((c) => c.name);

check('tokens: base carries exactly the semantic vocabulary',
  JSON.stringify(baseNames), JSON.stringify(SEMANTIC_TOKENS));
check('tokens: dark carries exactly the semantic vocabulary',
  JSON.stringify(darkNames), JSON.stringify(SEMANTIC_TOKENS));
check('tokens: no legacy name in the base set',
  LEGACY_TOKENS.some((legacy) => baseNames.includes(legacy)), false);
check('tokens: no legacy name in the dark set',
  LEGACY_TOKENS.some((legacy) => darkNames.includes(legacy)), false);

// The three-mode mechanism needs the dark set to actually render
// differently: every core surface must differ between the two modes.
const MUST_DIFFER = [
  'window_background',
  'panel_background',
  'card_background',
  'selected_background',
  'text_primary',
  'text_secondary',
  'accent',
  'state_ok',
  'danger'
];
const baseValue = Object.fromEntries(baseColors.map((c) => [c.name, c.value]));
const darkValue = Object.fromEntries(darkColors.map((c) => [c.name, c.value]));
const same = MUST_DIFFER.filter((name) => baseValue[name] === darkValue[name]);
check('tokens: dark differs from light on every core surface',
  same.length > 0 ? 'same: ' + same.join(',') : 'all differ', 'all differ');

check('tokens: every base value is an ARGB literal',
  baseColors.every((c) => /^#[0-9A-Fa-f]{8}$/.test(c.value)), true);
check('tokens: every dark value is an ARGB literal',
  darkColors.every((c) => /^#[0-9A-Fa-f]{8}$/.test(c.value)), true);

// -- Part 3: no view source still names a legacy token --------------------------

function etsFiles(dir) {
  const out = [];
  for (const name of readdirSync(dir)) {
    const full = path.join(dir, name);
    if (statSync(full).isDirectory()) {
      out.push(...etsFiles(full));
    } else if (name.endsWith('.ets')) {
      out.push(full);
    }
  }
  return out;
}

// The scan below matches literal 'app.color.<legacy>' substrings only: a
// reference built by string concatenation (e.g. 'app.color.' + name) would
// slip through. No such construction exists in this tree today; a runtime
// or compiler-level check would be needed to catch one added later.
const offenders = [];
for (const file of etsFiles(etsDir)) {
  const text = readFileSync(file, 'utf8');
  for (const legacy of LEGACY_TOKENS) {
    if (text.includes('app.color.' + legacy)) {
      offenders.push(path.relative(etsDir, file) + ': ' + legacy);
    }
  }
}
check('views: no legacy color token referenced in any ets source',
  offenders.length > 0 ? offenders.join('; ') : 'clean', 'clean');

// -- Part 4: the font ladder (defined only; views adopt it from UI-1b on) -------

const floats = readJson(path.join('base', 'element', 'float.json')).float;
const floatNames = floats.map((f) => f.name);
check('fonts: ladder present, caption first',
  floatNames[0], 'font_caption');
const ladderValues = floats.map((f) => {
  const match = /^(\d+)fp$/.exec(f.value);
  return match === null ? -1 : Number(match[1]);
});
check('fonts: every value parses as fp',
  ladderValues.every((v) => v > 0), true);
check('fonts: ladder stays inside the 10-22fp range',
  ladderValues.every((v) => v >= 10 && v <= 22), true);
check('fonts: ladder is ascending',
  ladderValues.every((v, i) => i === 0 || v > ladderValues[i - 1]), true);

// -- Part 5: i18n key parity -----------------------------------------------------

const baseStrings = readJson(path.join('base', 'element', 'string.json')).string;
const zhStrings = readJson(path.join('zh_CN', 'element', 'string.json')).string;
const baseKeys = baseStrings.map((s) => s.name).sort();
const zhKeys = zhStrings.map((s) => s.name).sort();
check('i18n: base and zh_CN carry the same key set',
  JSON.stringify(baseKeys), JSON.stringify(zhKeys));
const themeKeys = ['settings_theme_light', 'settings_theme_dark'];
check('i18n: theme chip strings present in both sets',
  themeKeys.every((key) => baseKeys.includes(key) && zhKeys.includes(key)), true);

// -- Verdict ---------------------------------------------------------------------

if (failed > 0) {
  console.error('FAILED (' + failed + ' of ' + checks + ' checks)');
  process.exit(1);
}
console.log('ALL PASS (' + checks + ' checks)');

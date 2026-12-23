#!/usr/bin/env node
// Host-side check of WineTong's folder-import pure rules (Task M2-1).
//
// Runs the EXACT shipped source of
// entry/src/main/ets/service/FolderImportPlan.ets on the build host: the
// module imports nothing, so the script transpiles it with a TypeScript
// compiler, imports the result and asserts on it. Nothing here
// re-implements the rules it checks; the assertions cover the path joins,
// the name rule and the caps, including the acceptance-relevant names with
// spaces and Chinese characters.
//
// Usage:
//   WINETONG_TS_LIB=<typescript npm package dir> \
//     node winetong/tests/folder-import-plan-test.mjs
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
  'FolderImportPlan.ets');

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
  fileName: 'FolderImportPlan.mjs'
}).outputText;

const work = mkdtempSync(path.join(tmpdir(), 'winetong-folder-import-plan-'));
let failed = 0;
let checks = 0;
try {
  const outFile = path.join(work, 'FolderImportPlan.mjs');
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

  function chain(parts) {
    return parts.join('/');
  }

  // -- isValidImportName: spaces and Chinese names are names -------------------
  check('name: chinese+space exe', plan.isValidImportName('我的 游戏 v2.exe'), true);
  check('name: space folder', plan.isValidImportName('Program Files'), true);
  check('name: chinese only', plan.isValidImportName('资料'), true);
  check('name: empty', plan.isValidImportName(''), false);
  check('name: dot', plan.isValidImportName('.'), false);
  check('name: dotdot', plan.isValidImportName('..'), false);
  check('name: slash', plan.isValidImportName('a/b'), false);
  check('name: backslash', plan.isValidImportName('a\\b'), false);

  // -- joinFolderDest: structure round trip with spaces and Chinese ------------
  check('join: folder root',
    plan.joinFolderDest('/data/files/drive_c', '我的 目录', ''),
    '/data/files/drive_c/我的 目录');
  check('join: trailing slashes stripped',
    plan.joinFolderDest('/a/b///', 'App', 'sub/file 1.txt'),
    '/a/b/App/sub/file 1.txt');
  check('join: deep chinese round trip',
    plan.joinFolderDest('/z', '游戏 资料', '文档 说明/read me.txt'),
    '/z/游戏 资料/文档 说明/read me.txt');

  // -- folderRelDepth: children of the picked folder start at 1 ----------------
  check('depth: single', plan.folderRelDepth('a'), 1);
  check('depth: two', plan.folderRelDepth('一级/二级'), 2);
  check('depth: cap boundary', plan.folderRelDepth(chain(Array(32).fill('层'))), 32);
  check('depth: over cap', plan.folderRelDepth(chain(Array(33).fill('层'))), 33);

  // -- folderEntryRejection: null for everything a real tree holds -------------
  check('reject: normal exe', plan.folderEntryRejection('我的 游戏 v2.exe'), null);
  check('reject: nested space path', plan.folderEntryRejection('子 目录/data file.dat'), null);
  check('reject: dotfile passes', plan.folderEntryRejection('.gitignore'), null);
  check('reject: at depth cap', plan.folderEntryRejection(chain(Array(32).fill('d'))), null);
  check('reject: over depth cap', plan.folderEntryRejection(chain(Array(33).fill('d'))), 'depth');
  check('reject: over length cap',
    plan.folderEntryRejection('长'.repeat(1025)),
    'length');
  check('reject: reserved temp suffix',
    plan.folderEntryRejection('.winetong-import.part'),
    'temp-name');
  check('reject: reserved temp suffix nested',
    plan.folderEntryRejection('目录/.keep.winetong-import.part'),
    'temp-name');
  // The picked root name itself goes through the same plan check in
  // FileModel.importFolderFromPicker (Task M2-2 rider): a suffixed root is
  // rejected, a normal root name is unaffected.
  check('root: reserved temp suffix rejected',
    plan.folderEntryRejection('我的 程序.winetong-import.part'),
    'temp-name');
  check('root: normal name unaffected',
    plan.folderEntryRejection('我的 程序'),
    null);
  check('reject: name rule first (dotdot basename, over cap depth)',
    plan.folderEntryRejection(chain(Array(40).fill('d')) + '/..'),
    'name');
  check('reject: depth before length (short name, over cap depth)',
    plan.folderEntryRejection(chain(Array(33).fill('d')) + '/' + '长'.repeat(1200)),
    'depth');

  // -- importTempPath: hidden temp beside the final name -----------------------
  check('temp path',
    plan.importTempPath('/c/我的 目录', 'file 1.dat'),
    '/c/我的 目录/.file 1.dat.winetong-import.part');

  // -- exported caps: the constants the model and the plan share ---------------
  check('cap: depth constant', plan.FOLDER_IMPORT_MAX_DEPTH, 32);
  check('cap: length constant', plan.FOLDER_IMPORT_MAX_REL_PATH, 1024);
  check('cap: temp suffix constant', plan.IMPORT_TEMP_SUFFIX, '.winetong-import.part');
} finally {
  rmSync(work, { recursive: true, force: true });
}

console.log(checks + ' checks, ' + failed + ' failed');
process.exit(failed === 0 ? 0 : 1);

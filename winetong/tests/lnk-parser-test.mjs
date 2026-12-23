#!/usr/bin/env node
// Host-side check of WineTong's .lnk parser (Task M2-2).
//
// Runs the EXACT shipped source of entry/src/main/ets/service/LnkParser.ets
// on the build host: the module imports nothing, so the script transpiles it
// with a TypeScript compiler, imports the result and asserts on it. Nothing
// here re-implements the parser; every case feeds hand-built MS-SHLLINK
// byte buffers into the shipped parseLink and checks the result, including
// the tolerant cases that must return null without throwing.
//
// Usage (same mechanism as folder-import-plan-test.mjs):
//   WINETONG_TS_LIB=<typescript npm package dir> \
//     node winetong/tests/lnk-parser-test.mjs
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
  'LnkParser.ets');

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
  fileName: 'LnkParser.mjs'
}).outputText;

const work = mkdtempSync(path.join(tmpdir(), 'winetong-lnk-parser-'));
let failed = 0;
let checks = 0;
try {
  const outFile = path.join(work, 'LnkParser.mjs');
  writeFileSync(outFile, transpiled);
  const parser = await import(pathToFileURL(outFile).href);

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

  // ---- .lnk buffer builders ------------------------------------------------

  const CLSID = [0x01, 0x14, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00,
    0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46];
  const ENV_BLOCK_SIZE = 0x314;
  const ENV_SIGNATURE = 0xA0000001;

  const FLAGS = {
    idList: 0x01, linkInfo: 0x02, name: 0x04, relativePath: 0x08,
    workingDir: 0x10, args: 0x20, iconLocation: 0x40, unicode: 0x80
  };

  function u32Bytes(value) {
    return [value & 0xff, (value >>> 8) & 0xff, (value >>> 16) & 0xff, (value >>> 24) & 0xff];
  }

  function u16Bytes(value) {
    return [value & 0xff, (value >>> 8) & 0xff];
  }

  // One character as its UTF-16LE code units (surrogate pair beyond BMP).
  function utf16Units(out, code) {
    if (code > 0xffff) {
      const v = code - 0x10000;
      out.push(...u16Bytes(0xD800 + (v >> 10)), ...u16Bytes(0xDC00 + (v & 0x3ff)));
    } else {
      out.push(...u16Bytes(code));
    }
  }

  function utf16Length(text) {
    return [...text].reduce((n, c) => n + (c.codePointAt(0) > 0xffff ? 2 : 1), 0);
  }

  // Counted StringData string: u16 code-unit count, then the units.
  function countedString(text, uni) {
    const out = uni ? [...u16Bytes(utf16Length(text))] : [...u16Bytes([...text].length)];
    for (const c of [...text]) {
      const code = c.codePointAt(0);
      if (uni) {
        utf16Units(out, code);
      } else {
        out.push(code & 0xff);
      }
    }
    return out;
  }

  // NUL-terminated string inside a fixed-width field, NUL padded.
  function nulzString(text, uni, fieldBytes) {
    const out = [];
    for (const c of [...text]) {
      const code = c.codePointAt(0);
      if (uni) {
        utf16Units(out, code);
      } else {
        out.push(code & 0xff);
      }
    }
    if (uni) {
      utf16Units(out, 0);
    } else {
      out.push(0);
    }
    while (out.length < fieldBytes) {
      out.push(0);
    }
    return out;
  }

  // ShellLinkHeader: 0x4C bytes with the given LinkFlags (headerSize/clsid
  // overridable for the corrupt-header cases).
  function buildHeader(flags, opts = {}) {
    const out = [];
    out.push(...u32Bytes(opts.headerSize === undefined ? 0x4C : opts.headerSize));
    if (opts.breakClsid) {
      out.push(...CLSID.slice(0, 5), CLSID[5] ^ 0xff, ...CLSID.slice(6));
    } else {
      out.push(...CLSID);
    }
    out.push(...u32Bytes(flags));
    out.push(...u32Bytes(0)); // FileAttributes
    out.push(...u32Bytes(0), ...u32Bytes(0), ...u32Bytes(0)); // times
    out.push(...u32Bytes(0)); // FileSize
    out.push(...u32Bytes(0)); // IconIndex
    out.push(...u32Bytes(0)); // ShowCommand
    out.push(...u16Bytes(0), ...u16Bytes(0)); // HotKey, Reserved1
    out.push(...u32Bytes(0), ...u32Bytes(0), ...u32Bytes(0),
      ...u32Bytes(0), ...u32Bytes(0)); // Reserved2..6
    return out;
  }

  // LinkInfo: explicit-offset form for headerSize 0x1C/0x24, computed-offset
  // form for 0x0C. sizeOverride corrupts the recorded size without changing
  // the real one (the truncated-structure case).
  function buildLinkInfo({ ansiBase = '', uniBase = '', ansiSuffix = '', uniSuffix = '',
    headerSize = 0x1C, flags = 1, volumeIdSize = 0x10, sizeOverride = 0 } = {}) {
    const out = [];
    const slots = {};
    const values = {};
    out.push(...u32Bytes(0)); // size patched below
    out.push(...u32Bytes(headerSize));
    out.push(...u32Bytes(flags));
    if (headerSize >= 0x1C) {
      slots.volumeId = out.length; out.push(...u32Bytes(0));
      slots.basePath = out.length; out.push(...u32Bytes(0));
      slots.network = out.length; out.push(...u32Bytes(0));
      slots.suffix = out.length; out.push(...u32Bytes(0));
    }
    if (headerSize >= 0x24) {
      slots.uniBase = out.length; out.push(...u32Bytes(0));
      slots.uniSuffix = out.length; out.push(...u32Bytes(0));
    }
    if ((flags & 1) !== 0) {
      values.volumeId = out.length;
      out.push(...u32Bytes(volumeIdSize)); // VolumeIDSize
      out.push(...u32Bytes(3)); // DriveType (fixed disk)
      out.push(...u32Bytes(0x1234ABCD)); // serial
      out.push(...u32Bytes(0x14)); // VolumeLabelOffset
      while (out.length - values.volumeId < volumeIdSize) {
        out.push(0);
      }
    }
    if (ansiBase) {
      values.basePath = out.length;
      out.push(...nulzString(ansiBase, false, [...ansiBase].length + 1));
    }
    if (ansiSuffix) {
      values.suffix = out.length;
      out.push(...nulzString(ansiSuffix, false, [...ansiSuffix].length + 1));
    }
    if (uniBase) {
      values.uniBase = out.length;
      out.push(...nulzString(uniBase, true, utf16Length(uniBase) * 2 + 2));
    }
    if (uniSuffix) {
      values.uniSuffix = out.length;
      out.push(...nulzString(uniSuffix, true, utf16Length(uniSuffix) * 2 + 2));
    }
    const size = sizeOverride !== 0 ? sizeOverride : out.length;
    out.splice(0, 4, ...u32Bytes(size));
    if (headerSize >= 0x1C) {
      out.splice(slots.volumeId, 4, ...u32Bytes(values.volumeId === undefined ? 0 : values.volumeId));
      out.splice(slots.basePath, 4, ...u32Bytes(values.basePath === undefined ? 0 : values.basePath));
      out.splice(slots.network, 4, ...u32Bytes(0));
      out.splice(slots.suffix, 4, ...u32Bytes(values.suffix === undefined ? 0 : values.suffix));
    }
    if (headerSize >= 0x24) {
      out.splice(slots.uniBase, 4, ...u32Bytes(values.uniBase === undefined ? 0 : values.uniBase));
      out.splice(slots.uniSuffix, 4, ...u32Bytes(values.uniSuffix === undefined ? 0 : values.uniSuffix));
    }
    return out;
  }

  function buildEnvBlock(targetAnsi, targetUni) {
    const out = [...u32Bytes(ENV_BLOCK_SIZE), ...u32Bytes(ENV_SIGNATURE)];
    out.push(...nulzString(targetAnsi, false, 260));
    out.push(...nulzString(targetUni, true, 520));
    while (out.length < ENV_BLOCK_SIZE) {
      out.push(0);
    }
    return out;
  }

  function buildIdList(size, declaredSize) {
    const out = [...u16Bytes(declaredSize == null ? size : declaredSize)];
    for (let i = 0; i < size; i++) {
      out.push(i & 0xff);
    }
    return out;
  }

  // Assembles a full link from parts.
  function buildLink({ flags = 0, idListSize = null, idListDeclaredSize = null,
    linkInfo = null, strings = {}, envBlock = null, trailing = null } = {}) {
    let out = buildHeader(flags);
    if (idListSize !== null) {
      out.push(...buildIdList(idListSize, idListDeclaredSize));
    }
    if (linkInfo !== null) {
      out.push(...linkInfo);
    }
    if (strings.name !== undefined) {
      out.push(...countedString(strings.name, (flags & FLAGS.unicode) !== 0));
    }
    if (strings.relativePath !== undefined) {
      out.push(...countedString(strings.relativePath, (flags & FLAGS.unicode) !== 0));
    }
    if (strings.workingDir !== undefined) {
      out.push(...countedString(strings.workingDir, (flags & FLAGS.unicode) !== 0));
    }
    if (strings.arguments !== undefined) {
      out.push(...countedString(strings.arguments, (flags & FLAGS.unicode) !== 0));
    }
    if (strings.iconLocation !== undefined) {
      out.push(...countedString(strings.iconLocation, (flags & FLAGS.unicode) !== 0));
    }
    if (envBlock !== null) {
      out.push(...envBlock);
    }
    if (trailing !== null) {
      out.push(...trailing);
    }
    return new Uint8Array(out).buffer;
  }

  // A link whose LinkInfo points at a plain ANSI base path (headerSize 0x1C).
  const ANSI_TARGET = 'C:\\Program Files\\App\\app.exe';

  // ---- header / structural rejection ---------------------------------------

  check('reject: buffer shorter than the header',
    parser.parseLink(new Uint8Array(75).buffer), null);
  check('reject: header size not 0x4C',
    parser.parseLink(new Uint8Array(buildHeader(FLAGS.linkInfo, { headerSize: 0x48 })).buffer), null);
  check('reject: wrong CLSID',
    parser.parseLink(new Uint8Array(buildHeader(FLAGS.linkInfo, { breakClsid: true })).buffer), null);
  check('reject: all-zero buffer',
    parser.parseLink(new Uint8Array(200).buffer), null);
  check('reject: random garbage without throwing',
    (() => {
      const bytes = new Uint8Array(300);
      for (let i = 0; i < bytes.length; i++) {
        bytes[i] = (i * 37 + 11) & 0xff;
      }
      return parser.parseLink(bytes.buffer);
    })(), null);

  // ---- minimal valid link ---------------------------------------------------

  deep('parse: minimal ANSI LinkInfo target',
    parser.parseLink(buildLink({ flags: FLAGS.linkInfo, linkInfo: buildLinkInfo({ ansiBase: ANSI_TARGET }) })),
    { target: ANSI_TARGET, args: '', workdir: '', description: '' });
  deep('parse: unknown flag bits tolerated',
    parser.parseLink(buildLink({ flags: FLAGS.linkInfo | 0xF0000000, linkInfo: buildLinkInfo({ ansiBase: ANSI_TARGET }) })),
    { target: ANSI_TARGET, args: '', workdir: '', description: '' });

  // ---- LinkTargetIDList -----------------------------------------------------

  deep('parse: id list skipped, LinkInfo still decoded',
    parser.parseLink(buildLink({
      flags: FLAGS.idList | FLAGS.linkInfo, idListSize: 12,
      linkInfo: buildLinkInfo({ ansiBase: ANSI_TARGET })
    })),
    { target: ANSI_TARGET, args: '', workdir: '', description: '' });
  check('reject: declared id list size runs past the buffer',
    parser.parseLink(buildLink({
      flags: FLAGS.idList | FLAGS.linkInfo, idListSize: 12, idListDeclaredSize: 4000,
      linkInfo: buildLinkInfo({ ansiBase: ANSI_TARGET })
    })), null);

  // ---- LinkInfo ---------------------------------------------------------------

  check('reject: LinkInfo size runs past the buffer',
    parser.parseLink(buildLink({
      flags: FLAGS.linkInfo,
      linkInfo: buildLinkInfo({ ansiBase: ANSI_TARGET, sizeOverride: 0x7fffffff })
    })), null);
  check('reject: LinkInfo size below its own header',
    parser.parseLink(buildLink({
      flags: FLAGS.linkInfo,
      linkInfo: buildLinkInfo({ ansiBase: ANSI_TARGET, sizeOverride: 4 })
    })), null);
  deep('parse: unicode base path preferred over ANSI',
    parser.parseLink(buildLink({
      flags: FLAGS.linkInfo,
      linkInfo: buildLinkInfo({
        headerSize: 0x24, ansiBase: 'C:\\ansi\\a.exe', uniBase: 'C:\\unicode\\u.exe'
      })
    })),
    { target: 'C:\\unicode\\u.exe', args: '', workdir: '', description: '' });
  deep('parse: common path suffix appended',
    parser.parseLink(buildLink({
      flags: FLAGS.linkInfo,
      linkInfo: buildLinkInfo({ ansiBase: 'C:\\Program Files\\App', ansiSuffix: 'app.exe' })
    })),
    { target: 'C:\\Program Files\\App\\app.exe', args: '', workdir: '', description: '' });
  deep('parse: common path suffix not doubled',
    parser.parseLink(buildLink({
      flags: FLAGS.linkInfo,
      linkInfo: buildLinkInfo({ ansiBase: ANSI_TARGET, ansiSuffix: 'app.exe' })
    })),
    { target: ANSI_TARGET, args: '', workdir: '', description: '' });
  deep('parse: computed-offset LinkInfo (0x0C header)',
    parser.parseLink(buildLink({
      flags: FLAGS.linkInfo,
      linkInfo: buildLinkInfo({ headerSize: 0x0C, ansiBase: ANSI_TARGET })
    })),
    { target: ANSI_TARGET, args: '', workdir: '', description: '' });
  check('reject: network-only LinkInfo has no local base path',
    parser.parseLink(buildLink({
      flags: FLAGS.linkInfo,
      linkInfo: buildLinkInfo({ flags: 2 })
    })), null);

  // ---- StringData -------------------------------------------------------------

  deep('parse: unicode string fields decoded, later fields intact',
    parser.parseLink(buildLink({
      flags: FLAGS.linkInfo | FLAGS.name | FLAGS.relativePath | FLAGS.workingDir |
        FLAGS.args | FLAGS.iconLocation | FLAGS.unicode,
      linkInfo: buildLinkInfo({ ansiBase: ANSI_TARGET }),
      strings: {
        name: 'App 启动器',
        relativePath: 'Programs\\App\\App.lnk',
        workingDir: 'C:\\Program Files\\App',
        arguments: '-fullscreen --profile "我的 配置"',
        iconLocation: 'C:\\Program Files\\App\\app.exe,0'
      }
    })),
    {
      target: ANSI_TARGET,
      args: '-fullscreen --profile "我的 配置"',
      workdir: 'C:\\Program Files\\App',
      description: 'App 启动器'
    });
  deep('parse: ansi string fields decoded',
    parser.parseLink(buildLink({
      flags: FLAGS.linkInfo | FLAGS.workingDir | FLAGS.args,
      linkInfo: buildLinkInfo({ ansiBase: ANSI_TARGET }),
      strings: { workingDir: 'C:\\Temp', arguments: '/run' }
    })),
    { target: ANSI_TARGET, args: '/run', workdir: 'C:\\Temp', description: '' });
  check('reject: truncated trailing string field',
    parser.parseLink(new Uint8Array(buildLink({
      flags: FLAGS.linkInfo | FLAGS.workingDir | FLAGS.args,
      linkInfo: buildLinkInfo({ ansiBase: ANSI_TARGET }),
      strings: { workingDir: 'C:\\Temp', arguments: '/run' }
    })).slice(0, -6).buffer), null);

  deep('parse: Wine placeholder NUL description collapses to empty',
    parser.parseLink(buildLink({
      flags: FLAGS.linkInfo | FLAGS.name | FLAGS.unicode,
      linkInfo: buildLinkInfo({ ansiBase: ANSI_TARGET }),
      strings: { name: '\u0000' }
    })),
    { target: ANSI_TARGET, args: '', workdir: '', description: '' });
  deep('parse: whitespace-only description collapses to empty',
    parser.parseLink(buildLink({
      flags: FLAGS.linkInfo | FLAGS.name | FLAGS.unicode,
      linkInfo: buildLinkInfo({ ansiBase: ANSI_TARGET }),
      strings: { name: '   ' }
    })),
    { target: ANSI_TARGET, args: '', workdir: '', description: '' });
  deep('parse: surrogate pair description survives',
    parser.parseLink(buildLink({
      flags: FLAGS.linkInfo | FLAGS.name | FLAGS.unicode,
      linkInfo: buildLinkInfo({ ansiBase: ANSI_TARGET }),
      strings: { name: '音乐 𝄞 谱' }
    })).description,
    '音乐 𝄞 谱');

  // ---- environment-variable expansion -----------------------------------------

  deep('env: ProgramFiles expands',
    parser.parseLink(buildLink({
      flags: FLAGS.linkInfo,
      linkInfo: buildLinkInfo({ ansiBase: '%ProgramFiles%\\App\\app.exe' })
    })).target,
    'C:\\Program Files\\App\\app.exe');
  deep('env: lowercase windir matches case-insensitively',
    parser.parseLink(buildLink({
      flags: FLAGS.linkInfo,
      linkInfo: buildLinkInfo({ ansiBase: '%windir%\\notepad.exe' })
    })).target,
    'C:\\WINDOWS\\notepad.exe');
  deep('env: SystemRoot expands',
    parser.parseLink(buildLink({
      flags: FLAGS.linkInfo,
      linkInfo: buildLinkInfo({ ansiBase: '%SystemRoot%\\system32\\cmd.exe' })
    })).target,
    'C:\\WINDOWS\\system32\\cmd.exe');
  deep('env: ProgramFiles(x86) expands',
    parser.parseLink(buildLink({
      flags: FLAGS.linkInfo,
      linkInfo: buildLinkInfo({ ansiBase: '%ProgramFiles(x86)%\\App\\a.exe' })
    })).target,
    'C:\\Program Files (x86)\\App\\a.exe');
  deep('env: SystemDrive expands',
    parser.parseLink(buildLink({
      flags: FLAGS.linkInfo,
      linkInfo: buildLinkInfo({ ansiBase: '%SystemDrive%\\tools\\a.exe' })
    })).target,
    'C:\\tools\\a.exe');
  deep('env: HomeDrive expands',
    parser.parseLink(buildLink({
      flags: FLAGS.linkInfo,
      linkInfo: buildLinkInfo({ ansiBase: '%HomeDrive%\\tools\\a.exe' })
    })).target,
    'C:\\tools\\a.exe');
  deep('env: unknown variable stays raw',
    parser.parseLink(buildLink({
      flags: FLAGS.linkInfo,
      linkInfo: buildLinkInfo({ ansiBase: '%FOO%\\a.exe' })
    })).target,
    '%FOO%\\a.exe');
  deep('env: expansion reaches working dir and args',
    parser.parseLink(buildLink({
      flags: FLAGS.linkInfo | FLAGS.workingDir | FLAGS.args,
      linkInfo: buildLinkInfo({ ansiBase: ANSI_TARGET }),
      strings: { workingDir: '%ProgramFiles%\\App', arguments: '%SystemRoot%\\system32\\cmd.exe /c dir' }
    })),
    {
      target: ANSI_TARGET,
      args: 'C:\\WINDOWS\\system32\\cmd.exe /c dir',
      workdir: 'C:\\Program Files\\App',
      description: ''
    });
  deep('env: block provides the target when LinkInfo is absent',
    parser.parseLink(buildLink({
      flags: FLAGS.name | FLAGS.unicode,
      strings: { name: 'Notepad' },
      envBlock: buildEnvBlock('%SystemRoot%\\system32\\notepad.exe',
        '%SystemRoot%\\system32\\notepad.exe')
    })),
    {
      target: 'C:\\WINDOWS\\system32\\notepad.exe',
      args: '', workdir: '', description: 'Notepad'
    });
  deep('env: block unicode field preferred over ansi',
    parser.parseLink(buildLink({
      flags: 0,
      envBlock: buildEnvBlock('C:\\ansi\\a.exe', 'C:\\unicode\\u.exe')
    })).target,
    'C:\\unicode\\u.exe');
  deep('env: corrupt block size ends the walk, link survives',
    parser.parseLink(buildLink({
      flags: FLAGS.linkInfo,
      linkInfo: buildLinkInfo({ ansiBase: ANSI_TARGET }),
      trailing: [...u32Bytes(0xFFFFFF00), ...u32Bytes(0xB0000000), 1, 2, 3, 4]
    })).target,
    ANSI_TARGET);
  deep('expandWindowsEnv: uppercase variable name',
    parser.expandWindowsEnv('%PROGRAMFILES%\\a.exe'),
    'C:\\Program Files\\a.exe');
  deep('expandWindowsEnv: text without references unchanged',
    parser.expandWindowsEnv('C:\\plain\\path.exe'),
    'C:\\plain\\path.exe');
  deep('expandWindowsEnv: lone percent text without a pair unchanged',
    parser.expandWindowsEnv('100% sure.exe'),
    '100% sure.exe');

  // ---- no target ---------------------------------------------------------------

  check('reject: neither LinkInfo base path nor env block',
    parser.parseLink(buildLink({ flags: 0 })), null);

  // ---- windowsPathToCRelative --------------------------------------------------

  deep('path: backslashes to relative',
    parser.windowsPathToCRelative('C:\\Program Files\\App\\app.exe'),
    'Program Files/App/app.exe');
  deep('path: lowercase drive and forward slashes',
    parser.windowsPathToCRelative('c:/Program Files/App/app.exe'),
    'Program Files/App/app.exe');
  deep('path: dot components dropped',
    parser.windowsPathToCRelative('C:\\tools\\.\\a.exe'),
    'tools/a.exe');
  deep('path: doubled separators collapsed',
    parser.windowsPathToCRelative('C:\\\\tools\\\\a.exe'),
    'tools/a.exe');
  check('path: dotdot rejected', parser.windowsPathToCRelative('C:\\a\\..\\b.exe'), null);
  check('path: other drive rejected', parser.windowsPathToCRelative('Z:\\a\\b.exe'), null);
  check('path: unc path rejected', parser.windowsPathToCRelative('\\\\server\\share\\a.exe'), null);
  check('path: drive root rejected', parser.windowsPathToCRelative('C:\\'), null);
  check('workdir: drive root uses dot', parser.windowsPathToCRelative('C:\\', true), '.');
  check('workdir: other drive rejected', parser.windowsPathToCRelative('Z:\\Data', true), null);
  check('path: empty rejected', parser.windowsPathToCRelative(''), null);
  check('path: drive-relative without separator rejected',
    parser.windowsPathToCRelative('C:autoexec.bat'), null);
  deep('path: spaces and chinese preserved',
    parser.windowsPathToCRelative('C:\\Program Files (x86)\\我的 程序\\启动 器.exe'),
    'Program Files (x86)/我的 程序/启动 器.exe');
  deep('path: deep chain joins',
    parser.windowsPathToCRelative('C:\\a\\b\\c\\d\\e\\f.exe'),
    'a/b/c/d/e/f.exe');

  // The shortcut stores arguments without argv[0]. The Launch frame
  // preserves each value, including the empty argument.
  deep('args: whitespace only', parser.splitWindowsArguments(' \t '), []);
  deep('args: spaces, Unicode and an empty argument',
    parser.splitWindowsArguments('  --open\t"C:\\我的 文件\\Case.txt" ""  '),
    ['--open', 'C:\\我的 文件\\Case.txt', '']);
  deep('args: literal quotes and a trailing backslash',
    parser.splitWindowsArguments('"ab\\"c" "C:\\path\\\\" next'),
    ['ab"c', 'C:\\path\\', 'next']);
  deep('args: backslashes outside quotes are retained',
    parser.splitWindowsArguments('C:\\path\\ beta\\ gamma'),
    ['C:\\path\\', 'beta\\', 'gamma']);
  deep('args: doubled quote in a quoted argument',
    parser.splitWindowsArguments('"say ""Hi""" right'),
    ['say "Hi"', 'right']);
  deep('args: quoted segment inside a switch, unfinished final quote',
    parser.splitWindowsArguments('--open="my file" "rest of line'),
    ['--open=my file', 'rest of line']);

  // Run the shipped library store with only the HarmonyOS file calls mocked.
  // An update can encounter a v1 file written before launch options existed.
  const storeSource = readFileSync(path.join(path.dirname(sourcePath), 'AppLibraryStore.ets'), 'utf8');
  const storeCode = ts.transpileModule(storeSource, {
    compilerOptions: { target: ts.ScriptTarget.ES2020, module: ts.ModuleKind.CommonJS },
    fileName: 'AppLibraryStore.ts'
  }).outputText;
  const oldEntry = {
    id: 'c/Tools/App.exe', drive: 'C', relativePath: 'Tools/App.exe', name: 'My App',
    source: 'located', favorite: true, lastLaunchAt: 10
  };
  let stored = JSON.stringify({ schemaVersion: 1, entries: [oldEntry] });
  let pending = '';
  const fileIo = {
    OpenMode: { READ_WRITE: 1, CREATE: 2, TRUNC: 4 },
    readTextSync: () => stored,
    openSync: () => ({ fd: 1 }),
    writeSync: (_fd, value) => { pending = value; },
    fsyncSync: () => {},
    closeSync: () => {},
    renameSync: () => { stored = pending; }
  };
  const store = {};
  new Function('require', 'exports', storeCode)(name => {
    if (name === '@kit.CoreFileKit') return { fileIo };
    if (name === '@kit.PerformanceAnalysisKit') return { hilog: { warn() {}, error() {} } };
    throw new Error('Unexpected library dependency: ' + name);
  }, store);
  const context = { filesDir: '/app-files' };
  const legacy = store.loadLibrary(context);
  const defaults = { argumentsText: null, directory: null, windowsVersion: 0, renderer: 0 };
  deep('store: legacy ID and metadata preserved', legacy, [{
    id: oldEntry.id, drive: oldEntry.drive, relativePath: oldEntry.relativePath, name: oldEntry.name,
    source: oldEntry.source, builtin: false, favorite: oldEntry.favorite,
    lastLaunchAt: oldEntry.lastLaunchAt, args: [], workdir: '', hidden: false,
    launchSettings: defaults
  }]);
  check('store: builtin flag defaults off', legacy[0].builtin, false);
  const entry = store.createEntry('C', 'Tools/App.exe', 'Shortcut', 'located', ['--Open', '我的 文件', ''], 'Data');
  const variant = store.createEntry('C', 'Tools/App.exe', 'Other shortcut', 'located',
    ['--open', '我的 文件', ''], 'Data');
  const inRoot = store.createEntry('C', 'Tools/App.exe', 'Root shortcut', 'located', entry.args, '.');
  const builtinEntry = store.createEntry('C', 'windows/notepad.exe', 'Notepad', 'import', [], '', true);
  check('store: builtin flag carried on the entry', builtinEntry.builtin, true);
  check('store: builtin copy keeps the flag', store.copyLibraryEntry(builtinEntry).builtin, true);
  const trickyArgs = ['', '--file', 'C:\\中文 path\\', 'quotes" ', 'plain\\', 'a\\"b', '\t'];
  deep('args: settings reopens arguments without changing boundaries',
    parser.splitWindowsArguments(parser.formatWindowsArguments(trickyArgs)), trickyArgs);
  check('path: direct shortcut resolves an authorized Z target',
    parser.windowsPathToDriveRelative('z:\\Tools\\App.exe', 'Z'), 'Tools/App.exe');
  variant.hidden = true;
  variant.launchSettings = { argumentsText: '', directory: '.', windowsVersion: 3, renderer: 2 };
  const entries = store.markLaunched(store.toggleFavorite(legacy.concat(entry, variant, inRoot), entry.id),
    entry.id, 20);
  check('store: save shortcuts', store.saveLibrary(context, entries), true);
  deep('store: reload keeps distinct launches and their options', store.loadLibrary(context), [
    legacy[0], { ...entry, favorite: true, lastLaunchAt: 20 }, variant, inRoot
  ]);

  const shortcutBytes = buildLink({
    flags: FLAGS.linkInfo | FLAGS.args | FLAGS.workingDir,
    linkInfo: buildLinkInfo({ ansiBase: 'Z:\\TOOLS\\App.exe' }),
    strings: { workingDir: 'Z:\\tools', arguments: '--file "some file.txt"' }
  });
  const tree = {
    '/c': ['Check.lnk'], '/z': ['Known.exe', 'Tools'], '/z/Tools': ['App.exe']
  };
  const scannerIo = {
    OpenMode: { READ_ONLY: 0 },
    listFile: async p => tree[p] ?? [],
    statSync: p => ({ size: shortcutBytes.byteLength, isFile: () => !(p in tree) }),
    stat: async p => ({ isDirectory: () => p in tree }),
    lstat: async p => ({ isDirectory: () => p in tree, isFile: () => !(p in tree) }),
    open: async () => ({ fd: 1 }),
    read: async (_fd, buffer) => {
      new Uint8Array(buffer).set(new Uint8Array(shortcutBytes));
      return buffer.byteLength;
    },
    close: async () => {}
  };
  const scannerSource = readFileSync(path.join(path.dirname(sourcePath), 'StartMenuScanner.ets'), 'utf8');
  const scannerCode = ts.transpileModule(scannerSource, {
    compilerOptions: { target: ts.ScriptTarget.ES2020, module: ts.ModuleKind.CommonJS },
    fileName: 'StartMenuScanner.ts'
  }).outputText;
  const scanner = {};
  new Function('require', 'exports', scannerCode)(name => {
    if (name === '@kit.CoreFileKit') return { fileIo: scannerIo };
    if (name === '@kit.PerformanceAnalysisKit') return { hilog: { info() {}, warn() {} } };
    if (name === './LnkParser') return parser;
    if (name === './AppLibraryStore') return store;
    throw new Error('Unexpected scanner dependency: ' + name);
  }, scanner);
  const opened = await scanner.readShortcutEntry('/c', 'Check.lnk', '/c', '/z');
  deep('scanner: direct C shortcut resolves a Z executable and its launch options',
    [opened?.drive, opened?.relativePath, opened?.workdir, opened?.args],
    ['Z', 'Tools/App.exe', 'Tools', ['--file', 'some file.txt']]);
  check('scanner: direct shortcut needs an authorized Z root',
    await scanner.readShortcutEntry('/c', 'Check.lnk', '/c', ''), null);
  const portable = await scanner.scanPortablePrograms('/z', new Set(['z/Known.exe']));
  deep('scanner: Z scan skips existing entries and sees nested programs',
    portable.candidates.map(item => item.id), ['z/Tools/App.exe']);
} finally {
  rmSync(work, { recursive: true, force: true });
}

console.log(checks + ' checks, ' + failed + ' failed');
process.exit(failed === 0 ? 0 : 1);

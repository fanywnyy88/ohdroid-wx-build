// Tolerant Windows Shell Link (MS-SHLLINK) parser for WineTong's start-menu
// scan (Task M2-2). The module imports nothing on purpose: it is pure bytes
// in, result out, so tests/lnk-parser-test.mjs can transpile this exact
// source on the build host and assert on it — the shipped rules and the
// checked rules cannot drift. Everything with I/O or kit dependencies stays
// in StartMenuScanner.ets.
//
// Only the fields a later launch needs are decoded: the LinkInfo local base
// path (+ CommonPathSuffix), the working directory, the command-line
// arguments and the description. The LinkTargetIDList is skipped whole (it
// carries no usable path for this app) and unknown header/block kinds are
// ignored. Corruption policy: a truncated buffer, a bad header/CLSID or an
// out-of-range offset in the parts this parser depends on yields null —
// parseLink never throws, and the scanner simply counts the link as
// unreadable.

// The parsed payload of one shortcut. target is a Windows path (expanded
// where an expansion table below hits); args/workdir keep their Windows
// spelling from the shortcut; description is the
// NAME_STRING, collapsed to '' when the writer left it empty — Wine writes
// a placeholder NUL there, and rendering that as a display name produces
// invisible titles (the Wine reference learned this the hard way).
export interface ParsedLink {
  target: string;
  args: string;
  workdir: string;
  description: string;
}

// LinkFlags bits this parser reads (MS-SHLLINK 2.1.1). Unknown bits are
// ignored, not rejected — writers add flag bits the reader never heard of.
const LINK_FLAG_ID_LIST: number = 0x00000001;
const LINK_FLAG_LINK_INFO: number = 0x00000002;
const LINK_FLAG_HAS_NAME: number = 0x00000004;
const LINK_FLAG_HAS_RELATIVE_PATH: number = 0x00000008;
const LINK_FLAG_HAS_WORKING_DIR: number = 0x00000010;
const LINK_FLAG_HAS_ARGUMENTS: number = 0x00000020;
const LINK_FLAG_HAS_ICON_LOCATION: number = 0x00000040;
const LINK_FLAG_IS_UNICODE: number = 0x00000080;

// LinkInfoFlags (MS-SHLLINK 2.3): the link carries a VolumeID and a local
// base path. The network-link bit is not handled — this app scans local
// drive_c shortcuts only.
const LINK_INFO_VOLUME_AND_BASE_PATH: number = 0x00000001;

// Shell Link header: fixed 0x4C bytes ending at the StringData.
const SHELL_LINK_HEADER_SIZE: number = 0x4C;

// LinkClsid {00021401-0000-0000-C000-000000000046} as the little-endian
// byte sequence stored at header offset 4.
const LINK_CLSID: number[] = [0x01, 0x14, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00,
  0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46];

// ExtraData block signature of the optional EnvironmentVariableDataBlock
// (MS-SHLLINK 2.5.3): the link target expressed with environment-variable
// references, ANSI (260 bytes) then Unicode (520 bytes) in one 0x314 block.
const BLOCK_ENVIRONMENT_VARIABLE: number = 0xA0000001;
const ENV_BLOCK_ANSI_OFFSET: number = 8;
const ENV_BLOCK_ANSI_BYTES: number = 260;
const ENV_BLOCK_UNICODE_OFFSET: number = 8 + 260;
const ENV_BLOCK_UNICODE_BYTES: number = 520;

interface EnvVarEntry {
  name: string;
  value: string;
}

// Canonical Windows spellings for the variables shortcuts commonly carry
// (ExpandEnvironmentStrings semantics, matched case-insensitively). The
// values are the standard drive-C layout a Wine prefix creates; %SystemRoot%
// expands to C:\WINDOWS and the like — case is irrelevant here because the
// scanner re-resolves every path segment against the disk case-insensitively.
// Variables outside this table (per-user ones such as %APPDATA% included)
// have no drive-C spelling this app can vouch for: the reference stays raw,
// and the scanner drops targets that still carry %...% references.
const ENV_VAR_EXPANSIONS: EnvVarEntry[] = [
  { name: 'ProgramFiles', value: 'C:\\Program Files' },
  { name: 'ProgramFiles(x86)', value: 'C:\\Program Files (x86)' },
  { name: 'CommonProgramFiles', value: 'C:\\Program Files\\Common Files' },
  { name: 'CommonProgramFiles(x86)', value: 'C:\\Program Files (x86)\\Common Files' },
  { name: 'ProgramData', value: 'C:\\ProgramData' },
  { name: 'AllUsersProfile', value: 'C:\\ProgramData' },
  { name: 'SystemRoot', value: 'C:\\WINDOWS' },
  { name: 'WinDir', value: 'C:\\WINDOWS' },
  { name: 'SystemDrive', value: 'C:' },
  { name: 'HomeDrive', value: 'C:' }
];

function inBounds(pos: number, bytes: number, size: number): boolean {
  return pos >= 0 && bytes >= 0 && pos + bytes <= size;
}

function u16At(view: DataView, pos: number): number {
  return view.getUint16(pos, true);
}

function u32At(view: DataView, pos: number): number {
  return view.getUint32(pos, true);
}

// Drops trailing NUL padding and strings that hold nothing visible. Wine
// writes a placeholder NUL into empty NAME_STRING fields, so a count of 1
// with a zero code unit must not become a "\0" description.
function cleanStringData(value: string): string {
  let end: number = value.length;
  while (end > 0 && value.charCodeAt(end - 1) === 0) {
    end -= 1;
  }
  const body: string = value.substring(0, end).trim();
  for (let i = 0; i < body.length; i++) {
    const code: number = body.charCodeAt(i);
    if (code >= 0x20 && code !== 0x7f) {
      return body;
    }
  }
  return '';
}

// One counted StringData string (MS-SHLLINK 2.5): a u16 character count,
// then the characters — UTF-16LE when the header's IsUnicode flag is set,
// ANSI otherwise. Surrogate pairs survive because every code unit is
// appended in order. Non-ASCII ANSI bytes are decoded as Latin-1; modern
// writers emit Unicode strings, and a legacy mis-decoded description only
// hurts a display string, never the launch target.
function readCountedString(bytes: Uint8Array, pos: number, count: number,
  isUnicode: boolean): string {
  let out: string = '';
  if (isUnicode) {
    for (let i = 0; i < count; i++) {
      const at: number = pos + i * 2;
      if (at + 1 >= bytes.length) {
        break;
      }
      out += String.fromCharCode(bytes[at] | (bytes[at + 1] << 8));
    }
  } else {
    for (let i = 0; i < count; i++) {
      const at: number = pos + i;
      if (at >= bytes.length) {
        break;
      }
      out += String.fromCharCode(bytes[at]);
    }
  }
  return cleanStringData(out);
}

// Null-terminated string readers for the LinkInfo path fields, bounded by
// the LinkInfo end so a corrupt offset cannot walk off the buffer.
function readAnsiZ(bytes: Uint8Array, start: number, limit: number): string {
  let out: string = '';
  for (let i = start; i < limit && i < bytes.length; i++) {
    if (bytes[i] === 0) {
      break;
    }
    out += String.fromCharCode(bytes[i]);
  }
  return out;
}

function readUnicodeZ(bytes: Uint8Array, start: number, limit: number): string {
  let out: string = '';
  for (let i = start; i + 1 < limit && i + 1 < bytes.length; i += 2) {
    const unit: number = bytes[i] | (bytes[i + 1] << 8);
    if (unit === 0) {
      break;
    }
    out += String.fromCharCode(unit);
  }
  return out;
}

interface StringField {
  value: string;
  next: number;
}

// Reads one StringData field; null when the count or the payload runs past
// the buffer (a truncated string block invalidates everything after it).
function readStringField(view: DataView, bytes: Uint8Array, pos: number,
  size: number, isUnicode: boolean): StringField | null {
  if (!inBounds(pos, 2, size)) {
    return null;
  }
  const count: number = u16At(view, pos);
  const unit: number = isUnicode ? 2 : 1;
  if (!inBounds(pos + 2, count * unit, size)) {
    return null;
  }
  const field: StringField = {
    value: readCountedString(bytes, pos + 2, count, isUnicode),
    next: pos + 2 + count * unit
  };
  return field;
}

interface LinkInfoParts {
  basePath: string;
  suffix: string;
  next: number;
}

// LinkInfo (MS-SHLLINK 2.3): the local base path plus the optional common
// path suffix. Two on-disk forms exist — the 0x1C/0x24 header carries
// explicit offsets (the 0x24 header adds Unicode path offsets), the older
// 0x0C header only implies the base path behind the VolumeID. Null when the
// structure itself is truncated or nonsensical; an absent base path inside
// a well-formed LinkInfo is not an error (the caller falls back to the
// environment-variable block).
function parseLinkInfo(view: DataView, bytes: Uint8Array, pos: number,
  size: number): LinkInfoParts | null {
  if (!inBounds(pos, 12, size)) {
    return null;
  }
  const infoSize: number = u32At(view, pos);
  const headerSize: number = u32At(view, pos + 4);
  const infoFlags: number = u32At(view, pos + 8);
  if (infoSize < 12 || !inBounds(pos, infoSize, size)) {
    return null;
  }
  const end: number = pos + infoSize;
  let basePath: string = '';
  let suffix: string = '';
  if ((infoFlags & LINK_INFO_VOLUME_AND_BASE_PATH) !== 0) {
    if (headerSize < 12 || headerSize > infoSize) {
      return null;
    }
    if (headerSize >= 0x1C) {
      const unicodeBaseOffset: number = headerSize >= 0x24 ? u32At(view, pos + 28) : 0;
      const unicodeSuffixOffset: number = headerSize >= 0x24 ? u32At(view, pos + 32) : 0;
      const baseOffset: number = u32At(view, pos + 16);
      const suffixOffset: number = u32At(view, pos + 24);
      // An offset slot of 0 stands for "field not written" — it points back
      // into the LinkInfo header itself, so it never names a data field.
      if (unicodeBaseOffset !== 0) {
        const unicodeBase: string = readUnicodeZ(bytes, pos + unicodeBaseOffset, end);
        if (unicodeBase.length > 0) {
          basePath = unicodeBase;
        }
      }
      if (basePath.length === 0 && baseOffset !== 0) {
        basePath = readAnsiZ(bytes, pos + baseOffset, end);
      }
      if (unicodeSuffixOffset !== 0) {
        const unicodeSuffix: string = readUnicodeZ(bytes, pos + unicodeSuffixOffset, end);
        if (unicodeSuffix.length > 0) {
          suffix = unicodeSuffix;
        }
      }
      if (suffix.length === 0 && suffixOffset !== 0) {
        suffix = readAnsiZ(bytes, pos + suffixOffset, end);
      }
    } else {
      const volumeIdPos: number = pos + headerSize;
      if (!inBounds(volumeIdPos, 4, end)) {
        return null;
      }
      const volumeIdSize: number = u32At(view, volumeIdPos);
      const basePos: number = pos + headerSize + volumeIdSize;
      if (inBounds(basePos, 0, end)) {
        basePath = readAnsiZ(bytes, basePos, end);
      }
    }
  }
  const parts: LinkInfoParts = {
    basePath: basePath,
    suffix: suffix,
    next: pos + infoSize
  };
  return parts;
}

// EnvVarTarget of the environment-variable block: Unicode field first, ANSI
// fallback. Both are NUL-terminated inside their fixed-width fields.
function readEnvBlockTarget(bytes: Uint8Array, pos: number, size: number): string {
  const unicodeLimit: number = Math.min(pos + ENV_BLOCK_UNICODE_OFFSET +
    ENV_BLOCK_UNICODE_BYTES, size);
  const unicode: string = readUnicodeZ(bytes, pos + ENV_BLOCK_UNICODE_OFFSET,
    unicodeLimit);
  if (unicode.length > 0) {
    return unicode;
  }
  const ansiLimit: number = Math.min(pos + ENV_BLOCK_ANSI_OFFSET +
    ENV_BLOCK_ANSI_BYTES, size);
  return readAnsiZ(bytes, pos + ENV_BLOCK_ANSI_OFFSET, ansiLimit);
}

// Expands %VAR% references through the table above, matched without case.
// Anything the table does not know stays raw in the result — the scanner
// treats a target that still contains a %...% reference as unresolvable and
// counts the link as skipped.
export function expandWindowsEnv(value: string): string {
  return value.replace(/%([^%]+)%/g, (whole: string, name: string): string => {
    const wanted: string = name.toLowerCase();
    for (const entry of ENV_VAR_EXPANSIONS) {
      if (entry.name.toLowerCase() === wanted) {
        return entry.value;
      }
    }
    return whole;
  });
}

// Windows path from a shortcut to a drive-C relative path: C (case
// insensitive), separators unified to '/', empty and '.' components dropped,
// '..' rejected — the same component rule the library store applies. Null
// for anything that is not a plain path on drive C: other drives and UNC
// paths have no entry form. An empty remainder can name a working
// directory ('.' on the wire), but cannot name an executable.
export function windowsPathToCRelative(path: string, allowRoot: boolean = false): string | null {
  return windowsPathToDriveRelative(path, 'C', allowRoot);
}

export function windowsPathToDriveRelative(path: string, drive: 'C' | 'Z', allowRoot: boolean = false): string | null {
  const trimmed: string = path.trim();
  const driveMatch = trimmed.match(/^([A-Za-z]):[\\\/]+(.*)$/);
  if (driveMatch === null) {
    return null;
  }
  if (driveMatch[1].toUpperCase() !== drive) {
    return null;
  }
  const parts: string[] = driveMatch[2].split(/[\\\/]+/);
  const out: string[] = [];
  for (const part of parts) {
    if (part === '' || part === '.') {
      continue;
    }
    if (part === '..') {
      return null;
    }
    out.push(part);
  }
  if (out.length === 0) {
    return allowRoot ? '.' : null;
  }
  return out.join('/');
}

export function formatWindowsArguments(args: string[]): string {
  return args.map((arg: string): string => {
    if (arg.length > 0 && !/[ \t"]/.test(arg)) return arg;
    const quoted = arg.replace(/(\\*)"/g, (_match: string, slashes: string): string => slashes + slashes + '\\"');
    return '"' + quoted.replace(/\\+$/, (slashes: string): string => slashes + slashes) + '"';
  }).join(' ');
}

function isArgumentSeparator(ch: string): boolean {
  return ch === ' ' || ch === '\t';
}

// The shortcut holds only argv[1..], using Windows C runtime quoting.
// Spaces and tabs separate unquoted arguments. Backslashes are escapes only
// before a double quote. Paired quotes inside a quoted argument are literal.
// https://learn.microsoft.com/cpp/c-language/parsing-c-command-line-arguments
export function splitWindowsArguments(commandLine: string): string[] {
  const args: string[] = [];
  let cursor = 0;
  while (cursor < commandLine.length) {
    if (isArgumentSeparator(commandLine[cursor])) {
      cursor += 1;
      continue;
    }
    let arg = '';
    let quoted = false;
    while (cursor < commandLine.length) {
      let slashes = 0;
      while (commandLine[cursor] === '\\') {
        slashes += 1;
        cursor += 1;
      }
      const ch = commandLine[cursor];
      if (ch === '"') {
        arg += '\\'.repeat(Math.floor(slashes / 2));
        cursor += 1;
        if (slashes % 2 === 1) {
          arg += '"';
        } else if (quoted && commandLine[cursor] === '"') {
          arg += '"';
          cursor += 1;
        } else {
          quoted = !quoted;
        }
      } else {
        arg += '\\'.repeat(slashes);
        if (cursor === commandLine.length || (!quoted && isArgumentSeparator(ch))) {
          break;
        }
        arg += ch;
        cursor += 1;
      }
    }
    args.push(arg);
  }
  return args;
}

// Parses one Shell Link buffer. Returns null for anything it cannot vouch
// for (short buffer, wrong header size or CLSID, truncated LinkInfo or
// string data, no usable target); the internal guard catch only keeps a
// corrupt structure from surfacing as an exception — the documented
// contract is "null, never throw".
export function parseLink(bytes: ArrayBuffer): ParsedLink | null {
  try {
    const size: number = bytes.byteLength;
    if (size < SHELL_LINK_HEADER_SIZE) {
      return null;
    }
    const view: DataView = new DataView(bytes);
    const raw: Uint8Array = new Uint8Array(bytes);
    if (u32At(view, 0) !== SHELL_LINK_HEADER_SIZE) {
      return null;
    }
    for (let i = 0; i < LINK_CLSID.length; i++) {
      if (raw[4 + i] !== LINK_CLSID[i]) {
        return null;
      }
    }
    const flags: number = u32At(view, 0x14);
    let pos: number = SHELL_LINK_HEADER_SIZE;

    // LinkTargetIDList: the item-id list is present-and-shaped only; the
    // path this app launches comes from LinkInfo or the env block.
    if ((flags & LINK_FLAG_ID_LIST) !== 0) {
      if (!inBounds(pos, 2, size)) {
        return null;
      }
      const idListSize: number = u16At(view, pos);
      pos += 2;
      if (!inBounds(pos, idListSize, size)) {
        return null;
      }
      pos += idListSize;
    }

    let target: string = '';
    let suffix: string = '';
    if ((flags & LINK_FLAG_LINK_INFO) !== 0) {
      const info = parseLinkInfo(view, raw, pos, size);
      if (info === null) {
        return null;
      }
      target = info.basePath;
      suffix = info.suffix;
      pos = info.next;
    }

    // StringData in the fixed spec order; every present field is consumed
    // so the next field's offset stays correct. RELATIVE_PATH and
    // ICON_LOCATION carry nothing this task records and are read past.
    const isUnicode: boolean = (flags & LINK_FLAG_IS_UNICODE) !== 0;
    let description: string = '';
    let workdir: string = '';
    let args: string = '';
    if ((flags & LINK_FLAG_HAS_NAME) !== 0) {
      const field = readStringField(view, raw, pos, size, isUnicode);
      if (field === null) {
        return null;
      }
      description = field.value;
      pos = field.next;
    }
    if ((flags & LINK_FLAG_HAS_RELATIVE_PATH) !== 0) {
      const field = readStringField(view, raw, pos, size, isUnicode);
      if (field === null) {
        return null;
      }
      pos = field.next;
    }
    if ((flags & LINK_FLAG_HAS_WORKING_DIR) !== 0) {
      const field = readStringField(view, raw, pos, size, isUnicode);
      if (field === null) {
        return null;
      }
      workdir = field.value;
      pos = field.next;
    }
    if ((flags & LINK_FLAG_HAS_ARGUMENTS) !== 0) {
      const field = readStringField(view, raw, pos, size, isUnicode);
      if (field === null) {
        return null;
      }
      args = field.value;
      pos = field.next;
    }
    if ((flags & LINK_FLAG_HAS_ICON_LOCATION) !== 0) {
      const field = readStringField(view, raw, pos, size, isUnicode);
      if (field === null) {
        return null;
      }
      pos = field.next;
    }

    // ExtraData blocks: walk tolerantly (a bogus size ends the walk instead
    // of failing the link) and take the environment-variable target when the
    // LinkInfo carried no base path.
    let envTarget: string = '';
    while (inBounds(pos, 8, size)) {
      const blockSize: number = u32At(view, pos);
      if (blockSize < 8) {
        break;
      }
      if (u32At(view, pos + 4) === BLOCK_ENVIRONMENT_VARIABLE) {
        envTarget = readEnvBlockTarget(raw, pos, size);
        break;
      }
      if (!inBounds(pos, blockSize, size)) {
        break;
      }
      pos += blockSize;
    }
    if (target.length === 0) {
      target = envTarget;
    }
    if (target.length === 0) {
      return null;
    }
    // CommonPathSuffix: a few writers stop the base path at the directory
    // and put the file name in the suffix. Append it unless the base path
    // already ends with it (the Wine reference applies the same guard).
    const trimmedSuffix: string = suffix.replace(/[\\\/]+$/, '');
    if (trimmedSuffix.length > 0 &&
      !target.toLowerCase().endsWith(trimmedSuffix.toLowerCase())) {
      target = target.replace(/[\\\/]+$/, '') + '\\' + trimmedSuffix;
    }

    const parsed: ParsedLink = {
      target: expandWindowsEnv(target),
      args: args.length > 0 ? expandWindowsEnv(args) : '',
      workdir: workdir.length > 0 ? expandWindowsEnv(workdir) : '',
      description: description
    };
    return parsed;
  } catch (_) {
    return null;
  }
}

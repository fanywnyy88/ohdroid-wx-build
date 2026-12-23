#!/usr/bin/env node
// Host-side check of WineTong's PE icon parser (Task M2-3).
//
// Runs the EXACT shipped source of entry/src/main/ets/service/PeIconParser.ets
// on the build host: the module imports nothing, so the script transpiles it
// with a TypeScript compiler, imports the result and asserts on it. Nothing
// here re-implements the parser; every case feeds hand-built minimal PE
// byte fixtures (or DIB/RGBA buffers) into the shipped readPeIcon /
// dibToRgba / encodePngRgba and checks the result, including the tolerant
// cases that must return null without throwing. The PNG encoder output is
// verified independently with node zlib (inflate validates the adler32
// trailer) and a CRC32 computed in this file.
//
// Usage (same mechanism as lnk-parser-test.mjs):
//   WINETONG_TS_LIB=<typescript npm package dir> \
//     node winetong/tests/pe-icon-parser-test.mjs
//
// WINETONG_TS_LIB points at a TypeScript npm package directory (this
// machine keeps one inside the HarmonyOS command-line tooling installs; it
// is not part of this repository, so no path is recorded here). Without it
// the script exits 2 and says so. Exit 0 = all assertions passed.
import { createRequire } from 'node:module';
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { inflateSync } from 'node:zlib';
import path from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';

const scriptDir = path.dirname(fileURLToPath(import.meta.url));
const sourcePath = path.join(scriptDir, '..', 'entry', 'src', 'main', 'ets', 'service',
  'PeIconParser.ets');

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
  fileName: 'PeIconParser.mjs'
}).outputText;

const work = mkdtempSync(path.join(tmpdir(), 'winetong-pe-icon-parser-'));
let failed = 0;
let checks = 0;
try {
  const outFile = path.join(work, 'PeIconParser.mjs');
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

  function ok(label, condition) {
    check(label, condition, true);
  }

  function bytesEqual(label, arrayBuffer, expectedUint8) {
    checks += 1;
    const got = Buffer.from(arrayBuffer);
    const want = Buffer.from(expectedUint8);
    if (got.equals(want)) {
      console.log('ok ' + label);
      return;
    }
    failed += 1;
    console.error('FAIL ' + label + ': byte buffers differ (got ' + got.length +
      'B want ' + want.length + 'B)');
  }

  // ---- byte helpers ----------------------------------------------------------

  function u8(v) {
    return [v & 0xff];
  }

  function u16(v) {
    return [v & 0xff, (v >>> 8) & 0xff];
  }

  function u32(v) {
    return [v & 0xff, (v >>> 8) & 0xff, (v >>> 16) & 0xff, (v >>> 24) & 0xff];
  }

  function concat(parts) {
    const out = [];
    for (const part of parts) {
      out.push(...part);
    }
    return new Uint8Array(out);
  }

  // ---- minimal PE fixture builder --------------------------------------------
  //
  // File layout: DOS header (64 B) at 0, PE+COFF (24 B) at 64, optional
  // header (224 B, PE32) at 88, one .rsrc section header at 312, resource
  // section at RES_OFF. Resource RVAs are RES_RVA + section-relative offset.

  const RES_RVA = 0x1000;
  const RES_OFF = 1024;
  const RT_GROUP_ICON = 14;
  const RT_ICON = 3;

  // GRPICONDIR: reserved, type 1, count, then 14-byte directory entries.
  function groupBlob(candidates) {
    const out = [...u16(0), ...u16(1), ...u16(candidates.length)];
    for (const cand of candidates) {
      out.push(...u8(cand.w >= 256 ? 0 : cand.w), ...u8(cand.h >= 256 ? 0 : cand.h));
      out.push(...u8(0), ...u8(0)); // color count, reserved
      out.push(...u16(1)); // planes
      out.push(...u16(cand.bpp));
      out.push(...u32(0)); // bytesInRes (the parser takes the size from the data entry)
      out.push(...u16(cand.id));
    }
    return new Uint8Array(out);
  }

  function dirHeader(named, ids) {
    return new Uint8Array([...u32(0), ...u32(0), ...u16(0), ...u16(0), ...u16(named), ...u16(ids)]);
  }

  function dataEntry(rva, size) {
    return new Uint8Array([...u32(rva), ...u32(size), ...u32(0), ...u32(0)]);
  }

  // Assembles the .rsrc section: root -> {GROUP, ICON} type dirs -> lang
  // dirs -> data entries -> blobs. icons: [{ id, payload }]; candidates
  // drive the GRPICONDIR. opts.groupNamed uses a named (MAINICON-style)
  // group entry. Returns { bytes, offsets } with section-relative offsets
  // for patching. Directory blocks reserve header + entry space up front
  // (entries sit directly after their header); entry fields are filled
  // once every blob position is known.
  function buildRsrc(icons, candidates, opts = {}) {
    let cursor = 0;
    const offsets = {};
    const patches = [];
    const reserve = (bytes) => {
      const off = cursor;
      cursor += bytes.length;
      patches.push({ off: off, bytes: bytes });
      return off;
    };
    offsets.root = reserve(dirHeader(0, 2));
    const rootGroupEntry = cursor;
    cursor += 8;
    const rootIconEntry = cursor;
    cursor += 8;
    offsets.typeGroup = reserve(dirHeader(0, 1));
    const groupEntry = cursor;
    cursor += 8;
    offsets.groupLang = reserve(dirHeader(0, 1));
    const groupLangEntry = cursor;
    cursor += 8;
    offsets.groupData = reserve(dataEntry(0, 0));
    offsets.typeIcon = reserve(dirHeader(0, icons.length));
    // the icon directory's entries are one contiguous block after its header
    const iconEntryBase = cursor;
    cursor += icons.length * 8;
    const iconEntries = [];
    for (let i = 0; i < icons.length; i++) {
      iconEntries.push(iconEntryBase + i * 8);
    }
    offsets.iconLangs = [];
    offsets.iconDatas = [];
    for (let i = 0; i < icons.length; i++) {
      offsets.iconLangs.push(reserve(dirHeader(0, 1)));
      cursor += 8; // the single language entry, filled below
      offsets.iconDatas.push(reserve(dataEntry(0, 0)));
    }
    const blob = groupBlob(candidates);
    offsets.groupBlob = reserve(blob);
    offsets.iconBlobs = [];
    for (const icon of icons) {
      offsets.iconBlobs.push(reserve(icon.payload));
    }
    const view = new Uint8Array(cursor);
    for (const patchItem of patches) {
      view.set(patchItem.bytes, patchItem.off);
    }
    const dv = new DataView(view.buffer);
    const rva = (off) => RES_RVA + off;
    const SUB = 0x80000000;
    dv.setUint32(rootGroupEntry, RT_GROUP_ICON, true);
    dv.setUint32(rootGroupEntry + 4, offsets.typeGroup | SUB, true);
    dv.setUint32(rootIconEntry, RT_ICON, true);
    dv.setUint32(rootIconEntry + 4, offsets.typeIcon | SUB, true);
    if (opts.groupNamed) {
      // name flag in the id field; the "name offset" is never dereferenced
      // by the parser, so pointing it anywhere is fine for this fixture
      dv.setUint32(groupEntry, offsets.groupLang | SUB, true);
    } else {
      dv.setUint32(groupEntry, 1, true);
    }
    dv.setUint32(groupEntry + 4, offsets.groupLang | SUB, true);
    dv.setUint32(groupLangEntry, 0x409, true);
    dv.setUint32(groupLangEntry + 4, offsets.groupData, true);
    dv.setUint32(offsets.groupData, rva(offsets.groupBlob), true);
    dv.setUint32(offsets.groupData + 4, blob.length, true);
    for (let i = 0; i < icons.length; i++) {
      dv.setUint32(iconEntries[i], icons[i].id, true);
      dv.setUint32(iconEntries[i] + 4, offsets.iconLangs[i] | SUB, true);
      dv.setUint32(offsets.iconLangs[i] + 16, 0x409, true);
      dv.setUint32(offsets.iconLangs[i] + 20, offsets.iconDatas[i], true);
      dv.setUint32(offsets.iconDatas[i], rva(offsets.iconBlobs[i]), true);
      dv.setUint32(offsets.iconDatas[i] + 4, icons[i].payload.length, true);
    }
    if (opts.rootEntries !== undefined) {
      // patchable override of the root's named+id counts (bytes at +12..16)
      view[12] = opts.rootEntries[0];
      view[13] = opts.rootEntries[1];
      view[14] = opts.rootEntries[2];
      view[15] = opts.rootEntries[3];
    }
    return { bytes: view, offsets };
  }

  // Assembles the whole PE file around a built resource section.
  function buildPe(icons, candidates, opts = {}) {
    const rsrc = buildRsrc(icons, candidates, opts.rsrcOpts || {});
    let rsrcBytes = rsrc.bytes;
    if (opts.truncateRsrcTail) {
      rsrcBytes = rsrcBytes.subarray(0, rsrcBytes.length - opts.truncateRsrcTail);
    }
    const optSize = opts.optSize === undefined ? 224 : opts.optSize;
    const magic = opts.magic === undefined ? 0x10B : opts.magic;
    const numSections = opts.numSections === undefined ? 1 : opts.numSections;
    const resRva = opts.resRva === undefined ? RES_RVA : opts.resRva;

    const dos = new Uint8Array(64);
    const dosView = new DataView(dos.buffer);
    dosView.setUint16(0, 0x5A4D, true); // 'MZ'
    dosView.setUint32(0x3C, 64, true); // e_lfanew
    if (opts.breakMz) {
      dosView.setUint16(0, 0x4D41, true);
    }

    const pe = new Uint8Array(24);
    const peView = new DataView(pe.buffer);
    peView.setUint32(0, opts.breakPeSig ? 0x00455000 : 0x00004550, true);
    peView.setUint16(4, 0x014C, true); // machine i386
    peView.setUint16(6, numSections, true);
    peView.setUint16(20, optSize, true); // SizeOfOptionalHeader

    const opt = new Uint8Array(optSize);
    const optView = new DataView(opt.buffer);
    optView.setUint16(0, magic, true);
    // data directory #2 = the resource directory; PE32+ directories start
    // 16 bytes later than PE32 ones
    const dirEntryOff = (magic === 0x20B ? 112 : 96) + 16;
    if (optSize >= dirEntryOff + 8) {
      optView.setUint32(dirEntryOff, resRva, true);
      optView.setUint32(dirEntryOff + 4, rsrcBytes.length, true);
    }

    const section = new Uint8Array(40);
    const secView = new DataView(section.buffer);
    section.set([...'.rsrc'.split('').map((c) => c.charCodeAt(0)), 0, 0, 0], 0);
    secView.setUint32(8, rsrcBytes.length, true); // VirtualSize
    secView.setUint32(12, RES_RVA, true); // VirtualAddress
    secView.setUint32(16, rsrcBytes.length, true); // SizeOfRawData
    secView.setUint32(20, RES_OFF, true); // PointerToRawData

    const head = concat([dos, pe, opt, section]);
    const file = new Uint8Array(RES_OFF + rsrcBytes.length);
    file.set(head, 0);
    file.set(rsrcBytes, RES_OFF);
    return { file: file, offsets: rsrc.offsets, resRva: resRva };
  }

  function readerOf(file) {
    return (offset, length) => {
      if (offset < 0 || length <= 0 || offset + length > file.length) {
        return null;
      }
      const out = new Uint8Array(length);
      out.set(file.subarray(offset, offset + length));
      return out.buffer;
    };
  }

  function patch(view, fileOff, bytes) {
    view.set(bytes, fileOff);
  }

  // A 32bpp ICO-style DIB. pixelFn(x, y) returns [r, g, b, a] in TOP-DOWN
  // coordinates; the builder stores bottom-up BGRA. opts supply the AND
  // mask (andMaskFn(x, y) → true = transparent), a palette for ≤8bpp, or
  // field overrides for the corrupt-DIB cases.
  function buildDib(opts) {
    const width = opts.width;
    const height = opts.height;
    const bpp = opts.bpp === undefined ? 32 : opts.bpp;
    const hdrSize = opts.hdrSize === undefined ? 40 : opts.hdrSize;
    const compression = opts.compression === undefined ? 0 : opts.compression;
    const clrUsed = opts.clrUsed === undefined ? 0 : opts.clrUsed;
    const rawHeight = opts.rawHeight === undefined ? height * 2 : opts.rawHeight;
    const palette = opts.palette === undefined ? null : opts.palette;
    const andMaskFn = opts.andMaskFn === undefined ? null : opts.andMaskFn;
    const pixelFn = opts.pixelFn;
    const xorRow = Math.floor((width * bpp + 31) / 32) * 4;
    const andRow = Math.floor((width + 31) / 32) * 4;
    const paletteBytes = palette === null ? 0 : palette.length * 4;
    const total = hdrSize + paletteBytes + xorRow * height + (andMaskFn === null && bpp === 32 && opts.noAnd === undefined ? 0 : andRow * height);
    const buf = new Uint8Array(total);
    const dv = new DataView(buf.buffer);
    dv.setUint32(0, hdrSize, true);
    dv.setInt32(4, width, true);
    dv.setInt32(8, rawHeight, true);
    dv.setUint16(12, 1, true); // biPlanes
    dv.setUint16(14, bpp, true);
    dv.setUint32(16, compression, true);
    dv.setUint32(32, clrUsed, true);
    if (palette !== null) {
      palette.forEach((entry, idx) => {
        buf[hdrSize + idx * 4] = entry[2]; // B
        buf[hdrSize + idx * 4 + 1] = entry[1]; // G
        buf[hdrSize + idx * 4 + 2] = entry[0]; // R
        buf[hdrSize + idx * 4 + 3] = 0;
      });
    }
    const xorOff = hdrSize + paletteBytes;
    const andOff = xorOff + xorRow * height;
    for (let y = 0; y < height; y++) {
      const srcRow = xorOff + (height - 1 - y) * xorRow;
      const andRowOff = andOff + (height - 1 - y) * andRow;
      for (let x = 0; x < width; x++) {
        const pixel = pixelFn(x, y);
        if (bpp === 32) {
          buf[srcRow + x * 4] = pixel[2];
          buf[srcRow + x * 4 + 1] = pixel[1];
          buf[srcRow + x * 4 + 2] = pixel[0];
          buf[srcRow + x * 4 + 3] = pixel[3];
        } else if (bpp === 24) {
          buf[srcRow + x * 3] = pixel[2];
          buf[srcRow + x * 3 + 1] = pixel[1];
          buf[srcRow + x * 3 + 2] = pixel[0];
        } else if (bpp === 8) {
          buf[srcRow + x] = pixel[0];
        } else if (bpp === 4) {
          const idx = Math.floor(x / 2);
          if (x % 2 === 0) {
            buf[srcRow + idx] = (buf[srcRow + idx] & 0x0F) | (pixel[0] << 4);
          } else {
            buf[srcRow + idx] = (buf[srcRow + idx] & 0xF0) | (pixel[0] & 0x0F);
          }
        }
        if (andMaskFn !== null && andMaskFn(x, y)) {
          buf[andRowOff + Math.floor(x / 8)] |= 0x80 >>> (x % 8);
        }
      }
    }
    return buf;
  }

  // A payload that classifies as PNG (the parser passes it through verbatim;
  // decode happens in the image framework on device). Carries a valid IHDR
  // prefix (signature + IHDR chunk header declaring 32x32, without CRC —
  // the parser's guard stops before it); the trailing length marker lets
  // selection tests identify which candidate was returned.
  function pngPayload(markerLen) {
    const buf = new Uint8Array(33 + markerLen);
    buf.set([0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A], 0);
    const dv = new DataView(buf.buffer);
    dv.setUint32(8, 13, false); // IHDR chunk data length
    buf.set([0x49, 0x48, 0x44, 0x52], 12);
    dv.setUint32(16, 32, false); // width
    dv.setUint32(20, 32, false); // height
    buf[24] = 8; // bit depth
    buf[25] = 6; // color type RGBA
    for (let i = 0; i < markerLen; i++) {
      buf[33 + i] = i & 0xff;
    }
    return buf;
  }

  // A 32×32 opaque 32bpp DIB with one recognizable pixel, for the full
  // PE-walk + DIB-conversion round trip.
  const dib32 = buildDib({
    width: 32,
    height: 32,
    pixelFn: (x, y) => (x === 5 && y === 7 ? [255, 128, 3, 255] : [10, 20, 30, 255])
  });

  // ---- PE walk: valid extraction ---------------------------------------------

  {
    const icons = [{ id: 1, payload: dib32 }];
    const built = buildPe(icons, [{ w: 32, h: 32, bpp: 32, id: 1 }]);
    const payload = parser.readPeIcon(readerOf(built.file));
    ok('walk: icon found', payload !== null);
    check('walk: dib classified as dib', payload.isPng, false);
    bytesEqual('walk: payload bytes verbatim', payload.data, dib32);
    const rgba = parser.dibToRgba(payload.data);
    ok('walk: dib converts', rgba !== null);
    check('walk: dib width', rgba.width, 32);
    check('walk: dib height', rgba.height, 32);
    const px = new Uint8Array(rgba.pixels);
    const at = (x, y) => {
      const o = (y * 32 + x) * 4;
      return [px[o], px[o + 1], px[o + 2], px[o + 3]];
    };
    check('walk: pixel 5,7 red', at(5, 7)[0], 255);
    check('walk: pixel 5,7 green', at(5, 7)[1], 128);
    check('walk: pixel 5,7 blue', at(5, 7)[2], 3);
    check('walk: pixel 5,7 opaque', at(5, 7)[3], 255);
    check('walk: pixel 0,0 red', at(0, 0)[0], 10);
  }

  {
    const payload0 = pngPayload(5);
    const icons = [{ id: 4, payload: payload0 }];
    const built = buildPe(icons, [{ w: 32, h: 32, bpp: 32, id: 4 }]);
    const payload = parser.readPeIcon(readerOf(built.file));
    ok('walk: png payload found', payload !== null);
    check('walk: png classified as png', payload.isPng, true);
    bytesEqual('walk: png bytes verbatim', payload.data, payload0);
  }

  // ---- candidate selection -----------------------------------------------------

  {
    // 32x32 preferred over a smaller and a larger-but-still-≤64 entry.
    const p16 = pngPayload(16);
    const p32 = pngPayload(32);
    const p48 = pngPayload(48);
    const icons = [
      { id: 1, payload: p16 },
      { id: 2, payload: p32 },
      { id: 3, payload: p48 }
    ];
    const built = buildPe(icons, [
      { w: 16, h: 16, bpp: 32, id: 1 },
      { w: 32, h: 32, bpp: 32, id: 2 },
      { w: 48, h: 48, bpp: 32, id: 3 }
    ]);
    const payload = parser.readPeIcon(readerOf(built.file));
    bytesEqual('select: 32x32 preferred', payload.data, p32);
  }

  {
    // Without a 32x32 entry the largest ≤64 wins (48 over 16).
    const p16 = pngPayload(16);
    const p48 = pngPayload(48);
    const icons = [
      { id: 1, payload: p16 },
      { id: 2, payload: p48 }
    ];
    const built = buildPe(icons, [
      { w: 16, h: 16, bpp: 32, id: 1 },
      { w: 48, h: 48, bpp: 32, id: 2 }
    ]);
    bytesEqual('select: largest within 64px wins',
      parser.readPeIcon(readerOf(built.file)).data, p48);
  }

  {
    // A group that only carries oversized entries still yields its smallest
    // one (256-only modern icons must not fall back to the placeholder).
    const p128 = pngPayload(128);
    const p256 = pngPayload(256);
    const icons = [
      { id: 1, payload: p256 },
      { id: 2, payload: p128 }
    ];
    const built = buildPe(icons, [
      { w: 0, h: 0, bpp: 32, id: 1 }, // 0 encodes 256
      { w: 128, h: 128, bpp: 32, id: 2 }
    ]);
    bytesEqual('select: oversized-only group takes the smallest',
      parser.readPeIcon(readerOf(built.file)).data, p128);
  }

  {
    // Deeper color wins among equal-size 32x32 candidates.
    const p8 = pngPayload(8);
    const p24 = pngPayload(24);
    const icons = [
      { id: 1, payload: p8 },
      { id: 2, payload: p24 }
    ];
    const built = buildPe(icons, [
      { w: 32, h: 32, bpp: 8, id: 1 },
      { w: 32, h: 32, bpp: 24, id: 2 }
    ]);
    bytesEqual('select: deeper color preferred at equal size',
      parser.readPeIcon(readerOf(built.file)).data, p24);
  }

  // ---- structural rejection -----------------------------------------------------

  check('reject: not MZ', parser.readPeIcon(readerOf(buildPe([], [], { breakMz: true }).file)), null);
  check('reject: broken PE signature',
    parser.readPeIcon(readerOf(buildPe([], [], { breakPeSig: true }).file)), null);
  check('reject: no resource directory (resRva 0)',
    parser.readPeIcon(readerOf(buildPe([], [], { resRva: 0 }).file)), null);
  check('reject: resource RVA unmapped',
    parser.readPeIcon(readerOf(buildPe([], [], { resRva: 0x90000 }).file)), null);
  check('reject: zero sections',
    parser.readPeIcon(readerOf(buildPe([], [], { numSections: 0 }).file)), null);
  check('reject: section count beyond the cap',
    parser.readPeIcon(readerOf(buildPe([], [], { numSections: parser.MAX_SECTION_COUNT + 1 }).file)), null);
  check('reject: bad optional header magic',
    parser.readPeIcon(readerOf(buildPe([], [], { magic: 0x0BB }).file)), null);
  check('reject: optional header too small for data directories',
    parser.readPeIcon(readerOf(buildPe([], [], { optSize: 64 }).file)), null);

  {
    // Resource root with no entries: neither type directory can be found.
    const built = buildPe([{ id: 1, payload: dib32 }], [{ w: 32, h: 32, bpp: 32, id: 1 }],
      { rsrcOpts: { rootEntries: [0, 0, 0, 0] } });
    check('reject: empty resource root',
      parser.readPeIcon(readerOf(built.file)), null);
  }

  {
    // Corrupted root entry count (named entries absurdly high).
    const built = buildPe([{ id: 1, payload: dib32 }], [{ w: 32, h: 32, bpp: 32, id: 1 }],
      { rsrcOpts: { rootEntries: [0, 0xff, 0, 2] } });
    check('reject: resource root entry count out of bounds',
      parser.readPeIcon(readerOf(built.file)), null);
  }

  {
    // No RT_ICON directory: the group exists but its candidates are
    // unreadable, so no payload can be produced.
    const built = buildPe([{ id: 1, payload: dib32 }], [{ w: 32, h: 32, bpp: 32, id: 1 }]);
    const view = new Uint8Array(built.file);
    const rootIconEntryOff = RES_OFF + built.offsets.root + 24;
    patch(view, rootIconEntryOff, u32(RT_ICON - 1)); // type 13 instead of 3
    check('reject: missing RT_ICON directory',
      parser.readPeIcon(readerOf(view)), null);
  }

  {
    // Group blob truncated: the data entry claims more than the file holds.
    const built = buildPe([{ id: 1, payload: dib32 }], [{ w: 32, h: 32, bpp: 32, id: 1 }]);
    const view = new Uint8Array(built.file);
    const sizeOff = RES_OFF + built.offsets.groupData + 4;
    const dv = new DataView(view.buffer);
    dv.setUint32(sizeOff, 0x100000, true); // claims 1 MiB, file has ~1 KiB+section
    check('reject: group blob truncated', parser.readPeIcon(readerOf(view)), null);
  }

  {
    // Icon payload truncated past the file end: the candidate is skipped and
    // the next one is used.
    const pA = pngPayload(21);
    const pB = pngPayload(22);
    const built = buildPe([
      { id: 1, payload: pA },
      { id: 2, payload: pB }
    ], [
      { w: 32, h: 32, bpp: 32, id: 1 },
      { w: 16, h: 16, bpp: 32, id: 2 }
    ]);
    const view = new Uint8Array(built.file);
    const dv = new DataView(view.buffer);
    const sizeOff = RES_OFF + built.offsets.iconDatas[0] + 4;
    dv.setUint32(sizeOff, view.length * 2, true); // impossible read length
    bytesEqual('fallback: unreadable candidate skipped',
      parser.readPeIcon(readerOf(view)).data, pB);
  }

  {
    // Icon payload RVA unmapped: the candidate is skipped, the next one is used.
    const pA = pngPayload(31);
    const pB = pngPayload(32);
    const built = buildPe([
      { id: 1, payload: pA },
      { id: 2, payload: pB }
    ], [
      { w: 32, h: 32, bpp: 32, id: 1 },
      { w: 16, h: 16, bpp: 32, id: 2 }
    ]);
    const view = new Uint8Array(built.file);
    const dv = new DataView(view.buffer);
    dv.setUint32(RES_OFF + built.offsets.iconDatas[0], 0xF00000, true);
    bytesEqual('fallback: unmapped candidate skipped',
      parser.readPeIcon(readerOf(view)).data, pB);
  }

  {
    // Oversize guard: a data entry beyond MAX_ICON_BYTES is skipped; a valid
    // smaller candidate still delivers.
    const pSmall = pngPayload(64);
    const built = buildPe([
      { id: 1, payload: pngPayload(1024) },
      { id: 2, payload: pSmall }
    ], [
      { w: 64, h: 64, bpp: 32, id: 1 },
      { w: 32, h: 32, bpp: 32, id: 2 }
    ]);
    const view = new Uint8Array(built.file);
    const dv = new DataView(view.buffer);
    dv.setUint32(RES_OFF + built.offsets.iconDatas[0] + 4, parser.MAX_ICON_BYTES + 1, true);
    bytesEqual('guard: oversize candidate skipped',
      parser.readPeIcon(readerOf(view)).data, pSmall);
  }

  {
    // Oversize-only group: nothing deliverable, null (caller shows default).
    const built = buildPe([{ id: 1, payload: pngPayload(1024) }],
      [{ w: 32, h: 32, bpp: 32, id: 1 }]);
    const view = new Uint8Array(built.file);
    const dv = new DataView(view.buffer);
    dv.setUint32(RES_OFF + built.offsets.iconDatas[0] + 4, parser.MAX_ICON_BYTES + 1, true);
    check('reject: only an oversize candidate',
      parser.readPeIcon(readerOf(view)), null);
  }

  {
    // PNG dimension guard: a PNG-signed blob whose IHDR declares absurd
    // dimensions (the blob itself is tiny) must not leave the parser — the
    // image framework would decode a gigapixel PixelMap. IHDR width/height
    // are big-endian at payload offset 16/20.
    const huge = pngPayload(16);
    new DataView(huge.buffer).setUint32(16, 100000, false);
    new DataView(huge.buffer).setUint32(20, 100000, false);
    const built = buildPe([{ id: 1, payload: huge }], [{ w: 32, h: 32, bpp: 32, id: 1 }]);
    check('guard: png declaring huge dimensions rejected',
      parser.readPeIcon(readerOf(built.file)), null);
  }

  {
    // Exactly at the parser's edge guard the PNG candidate is accepted.
    const capped = pngPayload(16);
    new DataView(capped.buffer).setUint32(16, parser.MAX_ICON_EDGE, false);
    new DataView(capped.buffer).setUint32(20, parser.MAX_ICON_EDGE, false);
    const built = buildPe([{ id: 1, payload: capped }], [{ w: 32, h: 32, bpp: 32, id: 1 }]);
    const payload = parser.readPeIcon(readerOf(built.file));
    ok('guard: png at the dimension cap accepted', payload !== null);
    check('guard: capped png classified as png', payload !== null && payload.isPng, true);
  }

  {
    // A PNG-signature blob whose first chunk is not IHDR is malformed and
    // rejected; a zero-dimension IHDR likewise.
    const noIhdr = pngPayload(16);
    noIhdr.set([0x4A, 0x48, 0x44, 0x52], 12); // 'JHDR'
    const builtNoIhdr = buildPe([{ id: 1, payload: noIhdr }],
      [{ w: 32, h: 32, bpp: 32, id: 1 }]);
    check('guard: png without an IHDR first chunk rejected',
      parser.readPeIcon(readerOf(builtNoIhdr.file)), null);

    const zero = pngPayload(16);
    new DataView(zero.buffer).setUint32(16, 0, false);
    new DataView(zero.buffer).setUint32(20, 0, false);
    const builtZero = buildPe([{ id: 1, payload: zero }], [{ w: 32, h: 32, bpp: 32, id: 1 }]);
    check('guard: png with zero declared dimensions rejected',
      parser.readPeIcon(readerOf(builtZero.file)), null);
  }

  {
    // A blob without the PNG signature is not treated as a PNG candidate:
    // it comes back as a DIB payload and the DIB converter rejects it
    // (pre-guard behavior, pinned).
    const junk = new Uint8Array(64);
    for (let i = 0; i < junk.length; i++) {
      junk[i] = (i * 31 + 7) & 0xff;
    }
    check('guard: non-png blob not classified as png',
      parser.isPngPayload(junk.buffer), false);
    check('guard: non-png blob rejected by the dib converter',
      parser.dibToRgba(junk.buffer), null);
  }

  {
    // Cyclic resource directory: an entry offset that self-references must
    // fail null. The walk has no recursion — its depth is fixed by
    // construction (root → type → lang → data) — and this pins the
    // no-hang property.
    const built = buildPe([{ id: 1, payload: dib32 }], [{ w: 32, h: 32, bpp: 32, id: 1 }]);
    const view = new Uint8Array(built.file);
    new DataView(view.buffer).setUint32(RES_OFF + built.offsets.typeGroup + 20,
      built.offsets.typeGroup | 0x80000000, true);
    check('reject: self-referencing group directory',
      parser.readPeIcon(readerOf(view)), null);
  }

  {
    // Two-node cycle on the icon path: the group resolves normally, but the
    // icon language directory's entry leads back to the type directory, so
    // every candidate read lands on directory headers and fails null.
    const built = buildPe([{ id: 1, payload: dib32 }], [{ w: 32, h: 32, bpp: 32, id: 1 }]);
    const view = new Uint8Array(built.file);
    new DataView(view.buffer).setUint32(RES_OFF + built.offsets.iconLangs[0] + 20,
      built.offsets.typeIcon | 0x80000000, true);
    check('reject: two-node cycle on the icon path',
      parser.readPeIcon(readerOf(view)), null);
  }

  {
    // Named group entry (Delphi/BCB MAINICON style): the first group entry
    // carries the name flag in its id.
    const built = buildPe([{ id: 1, payload: dib32 }], [{ w: 32, h: 32, bpp: 32, id: 1 }],
      { rsrcOpts: { groupNamed: true } });
    const payload = parser.readPeIcon(readerOf(built.file));
    ok('walk: named group entry accepted', payload !== null);
    bytesEqual('walk: named group payload', payload.data, dib32);
  }

  {
    // PE32+ optional header (magic 0x20B, data directories at 112).
    const built = buildPe([{ id: 1, payload: dib32 }], [{ w: 32, h: 32, bpp: 32, id: 1 }],
      { magic: 0x20B, optSize: 240 });
    const payload = parser.readPeIcon(readerOf(built.file));
    ok('walk: PE32+ optional header works', payload !== null);
    bytesEqual('walk: PE32+ payload', payload.data, dib32);
  }

  {
    // A reader that fails everything must produce null, not a throw.
    check('reject: failing reader', parser.readPeIcon(() => null), null);
    // Deterministic garbage slices must produce null without throwing.
    let seed = 12345;
    const garbage = (offset, length) => {
      const out = new Uint8Array(length);
      for (let i = 0; i < length; i++) {
        seed = (seed * 1103515245 + 12345) & 0x7fffffff;
        out[i] = (seed >>> 16) & 0xff;
      }
      return out.buffer;
    };
    check('reject: deterministic garbage', parser.readPeIcon(garbage), null);
  }

  // ---- dibToRgba ------------------------------------------------------------------

  function rgbaAt(rgba, x, y) {
    const px = new Uint8Array(rgba.pixels);
    const o = (y * rgba.width + x) * 4;
    return [px[o], px[o + 1], px[o + 2], px[o + 3]];
  }

  {
    // 32bpp with a real alpha channel and an AND mask: per-pixel alpha
    // where written, mask transparency where the mask bit is set.
    const dib = buildDib({
      width: 4,
      height: 2,
      pixelFn: (x, y) => [x * 60, y * 100, 7, (x + y * 4) % 2 === 0 ? 255 : 128],
      andMaskFn: (x) => x === 3
    });
    const rgba = parser.dibToRgba(dib.buffer);
    ok('dib: 32bpp converts', rgba !== null);
    check('dib: 32bpp alpha written kept', rgbaAt(rgba, 0, 0)[3], 255);
    check('dib: 32bpp alpha half kept', rgbaAt(rgba, 1, 0)[3], 128);
    check('dib: 32bpp mask clears alpha', rgbaAt(rgba, 3, 0)[3], 0);
    check('dib: 32bpp color order', rgbaAt(rgba, 2, 1)[0], 120);
  }

  {
    // 32bpp with an all-zero (unwritten) alpha channel plus a mask: alpha
    // comes from the mask (opaque where unset, transparent where set).
    const dib = buildDib({
      width: 4,
      height: 2,
      pixelFn: () => [200, 100, 50, 0],
      andMaskFn: (x, y) => x === 0 && y === 1
    });
    const rgba = parser.dibToRgba(dib.buffer);
    check('dib: zero-alpha with mask opaque where unset', rgbaAt(rgba, 1, 0)[3], 255);
    check('dib: zero-alpha with mask clear where set', rgbaAt(rgba, 0, 1)[3], 0);
    check('dib: zero-alpha with mask keeps color', rgbaAt(rgba, 1, 0)[0], 200);
  }

  {
    // 32bpp all-zero alpha without any mask: fully opaque.
    const dib = buildDib({
      width: 4,
      height: 2,
      pixelFn: () => [200, 100, 50, 0],
      noAnd: true
    });
    const rgba = parser.dibToRgba(dib.buffer);
    check('dib: zero-alpha without mask forced opaque', rgbaAt(rgba, 2, 1)[3], 255);
  }

  {
    // 24bpp: BGR rows, opaque alpha.
    const dib = buildDib({
      width: 3,
      height: 2,
      bpp: 24,
      pixelFn: (x, y) => [x * 10 + 1, y * 10 + 2, x + y + 3]
    });
    const rgba = parser.dibToRgba(dib.buffer);
    ok('dib: 24bpp converts', rgba !== null);
    check('dib: 24bpp red', rgbaAt(rgba, 2, 1)[0], 21);
    check('dib: 24bpp green', rgbaAt(rgba, 2, 1)[1], 12);
    check('dib: 24bpp blue', rgbaAt(rgba, 2, 1)[2], 6);
    check('dib: 24bpp opaque', rgbaAt(rgba, 2, 1)[3], 255);
  }

  {
    // 8bpp with an explicit palette (biClrUsed=2).
    const dib = buildDib({
      width: 4,
      height: 2,
      bpp: 8,
      clrUsed: 2,
      palette: [[10, 20, 30], [240, 130, 70]],
      pixelFn: (x) => [x % 2]
    });
    const rgba = parser.dibToRgba(dib.buffer);
    ok('dib: 8bpp converts', rgba !== null);
    check('dib: 8bpp palette entry 0 red', rgbaAt(rgba, 0, 0)[0], 10);
    check('dib: 8bpp palette entry 1 green', rgbaAt(rgba, 1, 0)[1], 130);
    check('dib: 8bpp opaque', rgbaAt(rgba, 1, 0)[3], 255);
  }

  {
    // 4bpp: two palette indices per byte, high nibble first.
    const dib = buildDib({
      width: 4,
      height: 1,
      bpp: 4,
      clrUsed: 3,
      palette: [[1, 2, 3], [11, 12, 13], [21, 22, 23]],
      pixelFn: (x) => [x]
    });
    const rgba = parser.dibToRgba(dib.buffer);
    ok('dib: 4bpp converts', rgba !== null);
    check('dib: 4bpp high nibble', rgbaAt(rgba, 1, 0)[0], 11);
    check('dib: 4bpp low nibble', rgbaAt(rgba, 2, 0)[0], 21);
  }

  check('reject: dib too short', parser.dibToRgba(new Uint8Array(20).buffer), null);
  check('reject: core header size',
    parser.dibToRgba(buildDib({ width: 4, height: 2, hdrSize: 12,
      pixelFn: () => [0, 0, 0, 0] }).buffer), null);
  {
    // Header size field pointing past the buffer (a normal DIB whose
    // biSize was corrupted): rejected before any field is trusted.
    const dib = buildDib({ width: 4, height: 2, pixelFn: () => [1, 2, 3, 255] });
    const corrupted = dib.slice();
    new DataView(corrupted.buffer).setUint32(0, 4000, true);
    check('reject: header size beyond the buffer',
      parser.dibToRgba(corrupted.buffer), null);
  }
  check('reject: odd raw height',
    parser.dibToRgba(buildDib({ width: 4, height: 2, rawHeight: 3,
      pixelFn: () => [0, 0, 0, 0] }).buffer), null);
  check('reject: compressed dib',
    parser.dibToRgba(buildDib({ width: 4, height: 2, compression: 1,
      pixelFn: () => [0, 0, 0, 0] }).buffer), null);
  check('reject: zero width',
    parser.dibToRgba(buildDib({ width: 0, height: 2,
      pixelFn: () => [0, 0, 0, 0] }).buffer), null);
  check('reject: unsupported 1bpp',
    parser.dibToRgba(buildDib({ width: 4, height: 2, bpp: 1,
      pixelFn: () => [0] }).buffer), null);
  {
    // Truncated XOR rows: cut the buffer after the header (slice, so the
    // view carries its own shortened buffer).
    const dib = buildDib({ width: 8, height: 4, pixelFn: () => [1, 2, 3, 255] });
    check('reject: truncated xor rows', parser.dibToRgba(dib.slice(0, 44).buffer), null);
  }

  // ---- encodePngRgba ---------------------------------------------------------------

  // Independent CRC32 for chunk verification (PNG polynomial, not shared
  // with the parser's implementation beyond the algorithm itself).
  const CRC_TABLE = (() => {
    const table = new Uint32Array(256);
    for (let n = 0; n < 256; n++) {
      let c = n;
      for (let k = 0; k < 8; k++) {
        c = (c & 1) !== 0 ? 0xEDB88320 ^ (c >>> 1) : c >>> 1;
      }
      table[n] = c >>> 0;
    }
    return table;
  })();

  function crc32(buf, from, to) {
    let c = 0xFFFFFFFF;
    for (let i = from; i < to; i++) {
      c = CRC_TABLE[(c ^ buf[i]) & 0xFF] ^ (c >>> 8);
    }
    return (c ^ 0xFFFFFFFF) >>> 0;
  }

  // Walks the chunk structure and verifies every CRC; returns the metadata
  // and the IDAT payload.
  function parsePngStructure(arrayBuffer) {
    const buf = Buffer.from(arrayBuffer);
    const sig = Buffer.from([0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A]);
    if (!buf.subarray(0, 8).equals(sig)) {
      return null;
    }
    const dv = new DataView(buf.buffer, buf.byteOffset, buf.byteLength);
    const chunks = [];
    let pos = 8;
    while (pos < buf.length) {
      const len = dv.getUint32(pos);
      const type = buf.toString('ascii', pos + 4, pos + 8);
      const crc = dv.getUint32(pos + 8 + len);
      const computed = crc32(buf, pos + 4, pos + 8 + len);
      chunks.push({ type: type, len: len, crcOk: crc === computed });
      pos += 12 + len;
    }
    if (pos !== buf.length) {
      return null;
    }
    const ihdr = chunks.findIndex((c) => c.type === 'IHDR');
    if (ihdr !== 0) {
      return null;
    }
    const idat = chunks.filter((c) => c.type === 'IDAT');
    const idatPos = 8 + 12 + 13;
    const idatData = Buffer.from(buf.subarray(idatPos + 8, idatPos + 8 + idat[0].len));
    return {
      chunks: chunks,
      width: dv.getUint32(16),
      height: dv.getUint32(20),
      bitDepth: buf[24],
      colorType: buf[25],
      idatData: idatData
    };
  }

  function expectedRawRows(pixels, width, height) {
    const rows = Buffer.alloc(height * (1 + width * 4));
    let pos = 0;
    for (let y = 0; y < height; y++) {
      rows[pos] = 0; // filter None
      pos += 1;
      Buffer.from(pixels).copy(rows, pos, y * width * 4, (y + 1) * width * 4);
      pos += width * 4;
    }
    return rows;
  }

  {
    // 3x2 RGBA: structure, metadata, CRCs and the inflate round-trip
    // (inflateSync also validates the adler32 trailer).
    const width = 3;
    const height = 2;
    const pixels = new Uint8Array(width * height * 4);
    for (let i = 0; i < pixels.length; i++) {
      pixels[i] = (i * 17 + 3) & 0xff;
    }
    const png = parser.encodePngRgba(pixels.buffer, width, height);
    ok('png: encoded', png !== null);
    const structure = parsePngStructure(png);
    ok('png: structure and CRCs valid', structure !== null);
    check('png: width', structure.width, width);
    check('png: height', structure.height, height);
    check('png: bit depth', structure.bitDepth, 8);
    check('png: color type', structure.colorType, 6);
    check('png: chunk count', structure.chunks.length, 3);
    check('png: chunk order', structure.chunks.map((c) => c.type).join(','), 'IHDR,IDAT,IEND');
    const inflated = inflateSync(structure.idatData);
    ok('png: inflate round-trip', inflated.equals(expectedRawRows(pixels, width, height)));
  }

  {
    // Multi-block path: a 128x128 icon produces more than 65535 raw bytes,
    // so the deflate stream must carry several stored blocks.
    const width = 128;
    const height = 128;
    const pixels = new Uint8Array(width * height * 4);
    for (let i = 0; i < pixels.length; i++) {
      pixels[i] = (i * 7) & 0xff;
    }
    const png = parser.encodePngRgba(pixels.buffer, width, height);
    const structure = parsePngStructure(png);
    ok('png: multi-block structure valid', structure !== null);
    const inflated = inflateSync(structure.idatData);
    ok('png: multi-block round-trip', inflated.equals(expectedRawRows(pixels, width, height)));
  }

  check('png: null on zero width', parser.encodePngRgba(new ArrayBuffer(16), 0, 1), null);
  check('png: null on length mismatch', parser.encodePngRgba(new ArrayBuffer(12), 1, 1), null);
  check('png: null on dimension beyond the cap',
    parser.encodePngRgba(new ArrayBuffer(16), 8192, 1), null);

  // ---- isPngPayload / iconCacheKey ---------------------------------------------------

  check('png flag: signature detected', parser.isPngPayload(pngPayload(4).buffer), true);
  check('png flag: dib not png', parser.isPngPayload(dib32.buffer), false);
  check('png flag: short buffer', parser.isPngPayload(new Uint8Array(4).buffer), false);

  {
    const key = parser.iconCacheKey('/data/el2/drive_c/Tools/我的 程序.exe', 12345, 1700000000);
    check('key: deterministic', parser.iconCacheKey('/data/el2/drive_c/Tools/我的 程序.exe', 12345, 1700000000), key);
    ok('key: size changes the key', parser.iconCacheKey('/data/el2/drive_c/Tools/我的 程序.exe', 12346, 1700000000) !== key);
    ok('key: mtime changes the key', parser.iconCacheKey('/data/el2/drive_c/Tools/我的 程序.exe', 12345, 1700000001) !== key);
    ok('key: path changes the key', parser.iconCacheKey('/data/el2/drive_c/Tools/其他.exe', 12345, 1700000000) !== key);
    ok('key: sanitizes the basename', /^[0-9a-f]+_[A-Za-z0-9._-]+$/.test(key));
    const weird = parser.iconCacheKey('/tmp/a b/中文!!exe?.exe', 1, 1);
    ok('key: weird basename stays filename-safe', /^[0-9a-f]+_[A-Za-z0-9._-]+$/.test(weird));
  }
} finally {
  rmSync(work, { recursive: true, force: true });
}

console.log(checks + ' checks, ' + failed + ' failed');
process.exit(failed === 0 ? 0 : 1);

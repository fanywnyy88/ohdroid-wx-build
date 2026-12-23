// Pure PE icon-resource parser for WineTong (Task M2-3).
//
// The module imports nothing on purpose: it is byte slices in, result out,
// so tests/pe-icon-parser-test.mjs can transpile this exact source on the
// build host and assert on it — the shipped parser and the checked parser
// cannot drift (same pattern as LnkParser.ets). IconExtractor.ets wires the
// slice reader to fileIo and owns cache and decode; everything with kit
// dependencies stays there.
//
// Extraction is HAP-local (no guest round-trip): DOS header e_lfanew → PE
// signature + COFF header → optional header data directory #2 (.rsrc RVA) →
// section table (RVA → file-offset mapping) → resource directory tree
// (type → name → language → data entry) → RT_GROUP_ICON candidates →
// RT_ICON payload. The payload is either a PNG image (Vista+ icons) or an
// ICO-style DIB (BITMAPINFOHEADER followed by bottom-up XOR rows plus the
// 1bpp AND mask) that dibToRgba converts to top-down RGBA, which
// encodePngRgba wraps into a standalone PNG the image framework can decode.
//
// Every read goes through the SliceReader callback, so a walk touches only
// small slices of the executable (headers, directories, the chosen icon) —
// never the whole file. Any structural surprise (bad signature, truncated
// directory, oversize resource, failing read) yields null; no function in
// this module throws.
//
// The candidate walk, the DIB conversion and the cache-key hashing are
// adapted from the WineHua reference implementation: project WineHua,
// commit b55b2f57c1eba557206086050af1f2af22b6b0f8, path
// entry/src/main/ets/service/IconExtractor.ets, license LGPL-2.1. The PNG
// encoder, the candidate preference order and the 32bpp all-zero-alpha
// fallback are this project's additions; the license notice is kept per the
// upstream-reuse convention in the repository AGENTS.md.

// Resource types this parser walks (winuser.h RT_GROUP_ICON / RT_ICON).
const RT_GROUP_ICON: number = 14;
const RT_ICON: number = 3;

// Bounds that keep a corrupt PE from turning into huge reads or huge
// allocations. Real section counts stay below 100, resource directories
// below a few dozen entries, icon groups are a few hundred bytes and icon
// payloads (32-256 px entries) stay far below 1 MiB.
export const MAX_SECTION_COUNT: number = 128;
export const MAX_DIR_ENTRIES: number = 4096;
export const MAX_GROUP_BYTES: number = 64 * 1024;
export const MAX_ICON_BYTES: number = 1024 * 1024;
// Largest icon edge (width or height) the converter accepts; anything
// bigger would only waste memory for a display image 44 vp across.
export const MAX_ICON_EDGE: number = 4096;

// One file-slice read. The reader returns exactly `length` bytes starting
// at `offset`, or null when the read cannot be satisfied (past EOF, IO
// error, non-positive length). Implementations must not throw.
export type SliceReader = (offset: number, length: number) => ArrayBuffer | null;

// Icon payload found in the .rsrc section. data is either a complete PNG
// image (isPng) or an ICO-style DIB without a BITMAPFILEHEADER.
export interface PeIconPayload {
  data: ArrayBuffer;
  isPng: boolean;
}

// One candidate listed by an RT_GROUP_ICON resource. width/height read 256
// when the group directory stores 0 (the ICO convention for 256 px).
interface IconCandidate {
  width: number;
  height: number;
  bitCount: number;
  id: number;
}

// Top-down RGBA pixel buffer produced by dibToRgba.
export interface RgbaImage {
  pixels: ArrayBuffer;
  width: number;
  height: number;
}

// Resource-directory data entry (offset table of the .rsrc tree).
interface ResDataRef {
  dataRva: number;
  size: number;
}

// True when the buffer starts with the PNG magic. PNG-icon payloads are
// written to the cache verbatim; everything else goes through dibToRgba.
export function isPngPayload(data: ArrayBuffer): boolean {
  if (data.byteLength < 8) {
    return false;
  }
  const v = new Uint8Array(data);
  return v[0] === 0x89 && v[1] === 0x50 && v[2] === 0x4E && v[3] === 0x47;
}

// Sanity check applied to a PNG-classified payload before it may leave the
// parser: the first chunk must be IHDR and its declared dimensions must be
// non-zero and within MAX_ICON_EDGE. The payload blob itself is already
// size-capped by the caller, but the IHDR fields are attacker-controlled
// bytes — a crafted PE can carry a tiny PNG whose header claims a
// gigapixel image, and handing that to the image framework would decode a
// giant PixelMap instead of failing the null contract. The DIB path
// enforces the same edge inside dibToRgba, so both payload kinds are
// symmetric here. PNG fields are big-endian.
function pngHeaderSane(data: ArrayBuffer): boolean {
  if (data.byteLength < 24) {
    return false;
  }
  const dv = new DataView(data);
  if (dv.getUint32(12, false) !== 0x49484452) { // 'IHDR' after length + sig
    return false;
  }
  const width = dv.getUint32(16, false);
  const height = dv.getUint32(20, false);
  return width > 0 && height > 0 && width <= MAX_ICON_EDGE && height <= MAX_ICON_EDGE;
}

// Maps a resource RVA to a file offset through the section table. -1 when
// no section covers the [rva, rva+size) range (the caller fails the step).
function rvaToOffset(sections: ArrayBuffer, count: number, rva: number, size: number): number {
  const sv = new DataView(sections);
  for (let i = 0; i < count; i++) {
    const b = i * 40;
    const vsize = sv.getUint32(b + 8, true);
    const vaddr = sv.getUint32(b + 12, true);
    const rawSize = sv.getUint32(b + 16, true);
    const rawPtr = sv.getUint32(b + 20, true);
    if (rawPtr > 0 && rva >= vaddr && rva + size <= vaddr + Math.max(vsize, rawSize)) {
      return rawPtr + (rva - vaddr);
    }
  }
  return -1;
}

// Reads one resource-directory header entry count pair (named + id entries)
// at the directory's offset +12. -1 when the read fails or the count is
// out of bounds — a corrupt count must not become a huge entry read.
function dirEntryCount(reader: SliceReader, resOff: number, dirOff: number): number {
  const hdr = reader(resOff + dirOff + 12, 4);
  if (hdr === null) {
    return -1;
  }
  const hv = new DataView(hdr);
  const total = hv.getUint16(0, true) + hv.getUint16(2, true);
  if (total <= 0 || total > MAX_DIR_ENTRIES) {
    return -1;
  }
  return total;
}

// Walks one level of the resource directory tree and resolves the first
// matching data entry. wantId >= 0 selects the name-level entry whose id
// equals wantId (RT_ICON by the group's nId); wantId < 0 takes the first
// entry, accepting named resources — Delphi/BCB-built executables name
// their icon group MAINICON and would otherwise lose the whole group.
// Any read failure on one candidate continues with the next: a broken
// language directory must not kill a mixed directory.
function dirDataRef(reader: SliceReader, resOff: number, dirOff: number,
  wantId: number): ResDataRef | null {
  const total = dirEntryCount(reader, resOff, dirOff);
  if (total < 0) {
    return null;
  }
  const entries = reader(resOff + dirOff + 16, total * 8);
  if (entries === null) {
    return null;
  }
  const ev = new DataView(entries);
  for (let i = 0; i < total; i++) {
    const id = ev.getUint32(i * 8, true);
    const off = ev.getUint32(i * 8 + 4, true);
    if ((off & 0x80000000) === 0) {
      continue; // only subdirectories can lead to data at this level
    }
    // Named resources carry the name flag in the id's high bit; an exact
    // numeric match can never name one, so they only pass wantId < 0.
    if (wantId >= 0 && ((id & 0x80000000) !== 0 || (id & 0xFFFF) !== wantId)) {
      continue;
    }
    const langDir = off & 0x7FFFFFFF;
    const ltotal = dirEntryCount(reader, resOff, langDir);
    if (ltotal < 0) {
      continue;
    }
    const dentry = reader(resOff + langDir + 16, 8);
    if (dentry === null) {
      continue;
    }
    const dvv = new DataView(dentry);
    const dataOff = dvv.getUint32(4, true);
    if ((dataOff & 0x80000000) !== 0) {
      continue; // a language level never has subdirectories
    }
    const dataEntry = reader(resOff + dataOff, 8);
    if (dataEntry === null) {
      continue;
    }
    const dev = new DataView(dataEntry);
    return { dataRva: dev.getUint32(0, true), size: dev.getUint32(4, true) };
  }
  return null;
}

// Finds the subdirectory of the resource root that holds one resource type
// (RT_GROUP_ICON or RT_ICON). Returns the directory offset relative to the
// resource section, or -1 when the type is absent.
function findTypeDir(reader: SliceReader, resOff: number, typeId: number): number {
  const total = dirEntryCount(reader, resOff, 0);
  if (total < 0) {
    return -1;
  }
  const entries = reader(resOff + 16, total * 8);
  if (entries === null) {
    return -1;
  }
  const ev = new DataView(entries);
  for (let i = 0; i < total; i++) {
    const id = ev.getUint32(i * 8, true);
    const off = ev.getUint32(i * 8 + 4, true);
    if ((id & 0x80000000) === 0 && (id & 0xFFFF) === typeId && (off & 0x80000000) !== 0) {
      return off & 0x7FFFFFFF;
    }
  }
  return -1;
}

// Preference order over the group's icon candidates:
// 1. exact 32x32 (deeper color first) — the classic list/grid icon size;
// 2. the remaining entries within 64 px, largest area first (deeper color
//    on ties);
// 3. everything larger, smallest first — a group that only carries a
//    256 px entry still renders (the Image component scales down) instead
//    of falling back to the placeholder glyph.
// Ids dedupe so a corrupted first look-up is not retried on its twin.
function orderedCandidates(cands: IconCandidate[]): IconCandidate[] {
  const exact: IconCandidate[] = [];
  const small: IconCandidate[] = [];
  const rest: IconCandidate[] = [];
  for (const cand of cands) {
    if (cand.width === 32 && cand.height === 32) {
      exact.push(cand);
    } else if (Math.max(cand.width, cand.height) <= 64) {
      small.push(cand);
    } else {
      rest.push(cand);
    }
  }
  exact.sort((a: IconCandidate, b: IconCandidate): number => b.bitCount - a.bitCount);
  small.sort((a: IconCandidate, b: IconCandidate): number =>
    (b.width * b.height - a.width * a.height) || (b.bitCount - a.bitCount));
  rest.sort((a: IconCandidate, b: IconCandidate): number =>
    (a.width * a.height - b.width * b.height) || (b.bitCount - a.bitCount));
  const out: IconCandidate[] = [];
  const seen: Set<number> = new Set();
  for (const cand of exact.concat(small, rest)) {
    if (seen.has(cand.id)) {
      continue;
    }
    seen.add(cand.id);
    out.push(cand);
  }
  return out;
}

// Full walk: PE headers → .rsrc → RT_GROUP_ICON candidates → RT_ICON data.
// Returns null for every structural failure; the caller falls back to the
// default icon.
export function readPeIcon(reader: SliceReader): PeIconPayload | null {
  const dos = reader(0, 64);
  if (dos === null) {
    return null;
  }
  const dv = new DataView(dos);
  if (dv.getUint16(0, true) !== 0x5A4D) { // 'MZ'
    return null;
  }
  const peOff = dv.getUint32(0x3C, true); // e_lfanew
  if (peOff < 4 || peOff > 0x0FFFFFFF) {
    return null;
  }
  const pe = reader(peOff, 24);
  if (pe === null) {
    return null;
  }
  const pv = new DataView(pe);
  if (pv.getUint32(0, true) !== 0x00004550) { // 'PE\0\0'
    return null;
  }
  const numSections = pv.getUint16(6, true);
  const optSize = pv.getUint16(20, true);
  if (numSections === 0 || numSections > MAX_SECTION_COUNT) {
    return null;
  }
  const opt = reader(peOff + 24, optSize);
  if (opt === null || optSize < 2) {
    return null;
  }
  const ov = new DataView(opt);
  const magic = ov.getUint16(0, true);
  // Data directories start at 96 (PE32) / 112 (PE32+) into the optional
  // header; the resource directory is entry #2 (8 bytes each).
  const dirBase = magic === 0x20B ? 112 : (magic === 0x10B ? 96 : -1);
  if (dirBase < 0 || dirBase + 24 > optSize) {
    return null;
  }
  const resRva = ov.getUint32(dirBase + 16, true);
  if (resRva === 0) {
    return null; // no resource directory at all
  }
  const sections = reader(peOff + 24 + optSize, numSections * 40);
  if (sections === null) {
    return null;
  }
  const resOff = rvaToOffset(sections, numSections, resRva, 16);
  if (resOff < 0) {
    return null;
  }
  const groupDir = findTypeDir(reader, resOff, RT_GROUP_ICON);
  if (groupDir < 0) {
    return null;
  }
  const groupRef = dirDataRef(reader, resOff, groupDir, -1);
  if (groupRef === null || groupRef.size < 6 || groupRef.size > MAX_GROUP_BYTES) {
    return null;
  }
  const groupFileOff = rvaToOffset(sections, numSections, groupRef.dataRva, groupRef.size);
  if (groupFileOff < 0) {
    return null;
  }
  const grp = reader(groupFileOff, groupRef.size);
  if (grp === null) {
    return null;
  }
  const gv = new DataView(grp);
  const count = gv.getUint16(4, true);
  const cands: IconCandidate[] = [];
  for (let i = 0; i < count; i++) {
    const b = 6 + i * 14;
    if (b + 14 > groupRef.size) {
      break; // truncated directory entry list
    }
    cands.push({
      width: gv.getUint8(b) === 0 ? 256 : gv.getUint8(b),
      height: gv.getUint8(b + 1) === 0 ? 256 : gv.getUint8(b + 1),
      bitCount: gv.getUint16(b + 6, true),
      id: gv.getUint16(b + 12, true)
    });
  }
  const iconDir = findTypeDir(reader, resOff, RT_ICON);
  if (iconDir < 0) {
    return null;
  }
  for (const cand of orderedCandidates(cands)) {
    const ref = dirDataRef(reader, resOff, iconDir, cand.id);
    if (ref === null || ref.size <= 0 || ref.size > MAX_ICON_BYTES) {
      continue; // oversize or unreadable candidate: fall through to the next
    }
    const off = rvaToOffset(sections, numSections, ref.dataRva, ref.size);
    if (off < 0) {
      continue;
    }
    const data = reader(off, ref.size);
    if (data === null) {
      continue;
    }
    const png = isPngPayload(data);
    if (png && !pngHeaderSane(data)) {
      continue; // absurd or malformed IHDR: try the next candidate
    }
    return { data: data, isPng: png };
  }
  return null;
}

// Converts an ICO-style DIB (BITMAPINFOHEADER, bottom-up XOR rows, 1bpp AND
// mask) into top-down RGBA. Supports BI_RGB at 32/24/8/4 bpp; palette-based
// depths read the RGBQUAD table (biClrUsed, or 1 << bpp when unset); the
// AND mask marks transparent pixels. A 32bpp icon whose alpha channel is
// all zero was written by a tool that only filled the mask: its alpha comes
// from the AND mask when one is present and turns fully opaque otherwise.
// Returns null on any inconsistency; never throws.
export function dibToRgba(data: ArrayBuffer): RgbaImage | null {
  if (data.byteLength < 40) {
    return null;
  }
  const dv = new DataView(data);
  const hdrSize = dv.getUint32(0, true);
  // BITMAPINFOHEADER or larger (V4/V5 keep the first fields identical); the
  // 12-byte BITMAPCOREHEADER has a different layout and is rejected rather
  // than misread.
  if (hdrSize < 40 || hdrSize > data.byteLength) {
    return null;
  }
  const width = dv.getInt32(4, true);
  const rawHeight = dv.getInt32(8, true); // XOR + AND rows, hence doubled
  const bpp = dv.getUint16(14, true);
  const compression = dv.getUint32(16, true);
  const clrUsed = dv.getUint32(32, true);
  if (width <= 0 || rawHeight <= 0 || rawHeight % 2 !== 0 || compression !== 0) {
    return null;
  }
  if (width > MAX_ICON_EDGE || rawHeight / 2 > MAX_ICON_EDGE) {
    return null;
  }
  if (bpp !== 32 && bpp !== 24 && bpp !== 8 && bpp !== 4) {
    return null;
  }
  const height = rawHeight / 2;
  let palette: Uint8Array | null = null;
  let paletteCount = 0;
  if (bpp <= 8) {
    paletteCount = clrUsed > 0 ? clrUsed : (1 << bpp);
    if (hdrSize + paletteCount * 4 > data.byteLength) {
      return null;
    }
    palette = new Uint8Array(data, hdrSize, paletteCount * 4);
  }
  const xorOff = hdrSize + paletteCount * 4;
  const xorRow = Math.floor((width * bpp + 31) / 32) * 4;
  const andRow = Math.floor((width + 31) / 32) * 4;
  if (xorOff + xorRow * height > data.byteLength) {
    return null; // XOR rows truncated
  }
  const hasAnd = xorOff + xorRow * height + andRow * height <= data.byteLength;
  const andOff = xorOff + xorRow * height;
  const src = new Uint8Array(data);
  const out = new Uint8Array(width * height * 4);
  let alphaWritten = false; // any 32bpp pixel with a non-zero alpha channel
  for (let y = 0; y < height; y++) {
    const srcRow = xorOff + (height - 1 - y) * xorRow; // bottom-up → top-down
    const andRowOff = andOff + (height - 1 - y) * andRow;
    for (let x = 0; x < width; x++) {
      const o = (y * width + x) * 4;
      let r = 0;
      let g = 0;
      let b = 0;
      let a = 255;
      if (bpp === 32) {
        const p = srcRow + x * 4;
        b = src[p];
        g = src[p + 1];
        r = src[p + 2];
        a = src[p + 3];
        if (a !== 0) {
          alphaWritten = true;
        }
      } else if (bpp === 24) {
        const p = srcRow + x * 3;
        b = src[p];
        g = src[p + 1];
        r = src[p + 2];
      } else if (bpp === 8) {
        const idx = src[srcRow + x];
        if (palette !== null && idx < paletteCount) {
          b = palette[idx * 4];
          g = palette[idx * 4 + 1];
          r = palette[idx * 4 + 2];
        }
      } else { // 4bpp: two pixels per byte, high nibble first
        const byte = src[srcRow + Math.floor(x / 2)];
        const idx = (x % 2 === 0) ? (byte >> 4) : (byte & 0x0F);
        if (palette !== null && idx < paletteCount) {
          b = palette[idx * 4];
          g = palette[idx * 4 + 1];
          r = palette[idx * 4 + 2];
        }
      }
      // AND mask: a set bit marks the pixel transparent.
      if (hasAnd) {
        const andByte = src[andRowOff + Math.floor(x / 8)];
        if (((andByte >> (7 - (x % 8))) & 1) === 1) {
          a = 0;
        }
      }
      out[o] = r;
      out[o + 1] = g;
      out[o + 2] = b;
      out[o + 3] = a;
    }
  }
  // 32bpp with an unwritten (all-zero) alpha channel: the mask carries the
  // shape when present, otherwise the icon is opaque. The reference falls
  // back to opaque only without a mask and would render a masked icon
  // fully transparent; alpha here follows the mask in that case.
  if (bpp === 32 && !alphaWritten) {
    for (let y = 0; y < height; y++) {
      const andRowOff = andOff + (height - 1 - y) * andRow;
      for (let x = 0; x < width; x++) {
        let a = 255;
        if (hasAnd) {
          const andByte = src[andRowOff + Math.floor(x / 8)];
          a = (((andByte >> (7 - (x % 8))) & 1) === 1) ? 0 : 255;
        }
        out[(y * width + x) * 4 + 3] = a;
      }
    }
  }
  return { pixels: out.buffer as ArrayBuffer, width: width, height: height };
}

// ---- PNG encoding (RGBA pixels → standalone PNG) ---------------------------
//
// The Image framework decodes PNG everywhere, so the DIB path is wrapped as
// a real PNG instead of feeding raw RGBA into a PixelMap constructor (whose
// channel order the reference had to swap empirically). The stream is
// uncompressed on purpose — stored deflate blocks plus a CRC32 table are a
// few dozen lines of pure code that the host test verifies byte-exactly
// (inflate round-trip and checksums); icons are tiny, so the size is fine.

const PNG_SIGNATURE: number[] = [0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A];
const PNG_TYPE_IHDR: number[] = [0x49, 0x48, 0x44, 0x52];
const PNG_TYPE_IDAT: number[] = [0x49, 0x44, 0x41, 0x54];
const PNG_TYPE_IEND: number[] = [0x49, 0x45, 0x4E, 0x44];
// One stored deflate block carries at most 65535 literal bytes.
const DEFLATE_BLOCK_BYTES: number = 65535;

const CRC_TABLE: number[] = makeCrcTable();

function makeCrcTable(): number[] {
  const table: number[] = [];
  for (let n = 0; n < 256; n++) {
    let c = n;
    for (let k = 0; k < 8; k++) {
      c = (c & 1) !== 0 ? (0xEDB88320 ^ (c >>> 1)) : (c >>> 1);
    }
    table.push(c);
  }
  return table;
}

function crc32Over(buf: Uint8Array, from: number, to: number): number {
  let c = 0xFFFFFFFF;
  for (let i = from; i < to; i++) {
    c = CRC_TABLE[(c ^ buf[i]) & 0xFF] ^ (c >>> 8);
  }
  return (c ^ 0xFFFFFFFF) >>> 0;
}

function putU32be(buf: Uint8Array, pos: number, value: number): void {
  buf[pos] = (value >>> 24) & 0xFF;
  buf[pos + 1] = (value >>> 16) & 0xFF;
  buf[pos + 2] = (value >>> 8) & 0xFF;
  buf[pos + 3] = value & 0xFF;
}

function putU16le(buf: Uint8Array, pos: number, value: number): void {
  buf[pos] = value & 0xFF;
  buf[pos + 1] = (value >>> 8) & 0xFF;
}

// Encodes top-down RGBA pixels as a single-frame, 8-bit RGBA PNG: one IHDR,
// one IDAT holding a zlib stream of stored (uncompressed) deflate blocks,
// one IEND. Each scanline is prefixed with filter type 0 (None). Returns
// null on dimension/payload mismatch; never throws.
export function encodePngRgba(pixels: ArrayBuffer, width: number, height: number): ArrayBuffer | null {
  if (width <= 0 || height <= 0 || width > MAX_ICON_EDGE || height > MAX_ICON_EDGE) {
    return null;
  }
  const pixelBytes = width * height * 4;
  if (pixels.byteLength !== pixelBytes) {
    return null;
  }
  const src = new Uint8Array(pixels);
  const rawLen = height * (1 + width * 4);
  const blocks = Math.ceil(rawLen / DEFLATE_BLOCK_BYTES);
  // zlib stream: CMF/FLG header + stored blocks (5 bytes each) + adler32.
  const zlibLen = 2 + blocks * 5 + rawLen + 4;
  // PNG = signature + IHDR chunk + IDAT chunk + IEND chunk (each chunk is a
  // 4-byte length, 4-byte type, data, 4-byte CRC).
  const total = 8 + (12 + 13) + (12 + zlibLen) + 12;
  const out = new Uint8Array(total);
  for (let i = 0; i < 8; i++) {
    out[i] = PNG_SIGNATURE[i];
  }
  // IHDR: width, height, bit depth 8, color type 6 (RGBA), no interlace.
  putU32be(out, 8, 13);
  out.set(PNG_TYPE_IHDR, 12);
  putU32be(out, 16, width);
  putU32be(out, 20, height);
  out[24] = 8;
  out[25] = 6;
  out[26] = 0;
  out[27] = 0;
  out[28] = 0;
  putU32be(out, 29, crc32Over(out, 12, 29));
  // IDAT: zlib header, stored blocks over the filter-prefixed rows, adler.
  const idatTypePos = 33;
  const idatDataPos = 41;
  putU32be(out, idatTypePos, zlibLen);
  out.set(PNG_TYPE_IDAT, idatTypePos + 4);
  let pos = idatDataPos;
  out[pos] = 0x78;
  out[pos + 1] = 0x01; // (0x78 << 8 | 0x01) % 31 === 0, no preset dictionary
  pos += 2;
  let remaining = rawLen;
  let blockIndex = 0;
  // Adler-32 of the logical uncompressed stream, updated while copying: in
  // the physical buffer the payload is interleaved with block headers, so a
  // contiguous range over the output would cover the wrong bytes.
  let adlerA = 1;
  let adlerB = 0;
  // Copy pixel rows, interleaving each row's filter byte; rows continue
  // across deflate block boundaries.
  let row = 0;
  let columnInRow = 0; // position within the current row, filter byte included
  while (remaining > 0) {
    const blockLen = Math.min(DEFLATE_BLOCK_BYTES, remaining);
    out[pos] = blockIndex === blocks - 1 ? 1 : 0; // BFINAL, BTYPE=00 (stored)
    putU16le(out, pos + 1, blockLen);
    putU16le(out, pos + 3, blockLen ^ 0xFFFF);
    pos += 5;
    let left = blockLen;
    while (left > 0) {
      if (columnInRow === 0) {
        out[pos] = 0; // filter type None
        adlerA = (adlerA + 0) % 65521;
        adlerB = (adlerB + adlerA) % 65521;
        pos += 1;
        columnInRow = 1;
        left -= 1;
        continue;
      }
      const runStart = row * width * 4 + (columnInRow - 1);
      const run = Math.min(left, width * 4 - (columnInRow - 1));
      out.set(src.subarray(runStart, runStart + run), pos);
      for (let i = runStart; i < runStart + run; i++) {
        adlerA = (adlerA + src[i]) % 65521;
        adlerB = (adlerB + adlerA) % 65521;
      }
      pos += run;
      left -= run;
      columnInRow += run;
      if (columnInRow - 1 === width * 4) {
        row += 1;
        columnInRow = 0;
      }
    }
    remaining -= blockLen;
    blockIndex += 1;
  }
  // The adler trailer sits after the last block: header + blocks + rawLen.
  putU32be(out, idatDataPos + zlibLen - 4, ((adlerB << 16) | adlerA) >>> 0);
  putU32be(out, idatDataPos + zlibLen, crc32Over(out, idatTypePos + 4, idatDataPos + zlibLen));
  // IEND
  const iendPos = idatDataPos + zlibLen + 4;
  putU32be(out, iendPos, 0);
  out.set(PNG_TYPE_IEND, iendPos + 4);
  putU32be(out, iendPos + 8, crc32Over(out, iendPos + 4, iendPos + 8));
  return out.buffer as ArrayBuffer;
}

// Cache-key hash over path + size + mtime (Task M2-3 contract): a replaced
// executable (different size or modification time) maps to a different key,
// a cache hit therefore always matches the current file. djb2 over the
// joined fields, sanitized basename appended for readable cache listings.
export function iconCacheKey(path: string, size: number, mtime: number): string {
  let h = 5381;
  const text = path + '#' + size + '#' + mtime;
  for (let i = 0; i < text.length; i++) {
    h = (((h << 5) + h) + text.charCodeAt(i)) | 0;
  }
  const base = path.substring(path.lastIndexOf('/') + 1)
    .replace(/[^A-Za-z0-9._-]/g, '_')
    .substring(0, 40);
  return (h >>> 0).toString(16) + '_' + base;
}

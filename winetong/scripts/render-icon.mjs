#!/usr/bin/env node
// SPDX-License-Identifier: GPL-2.0-or-later
//
// render-icon.mjs — draws the WineTong launcher icon and writes a PNG.
//
// Usage (repo root or anywhere):
//   node winetong/scripts/render-icon.mjs OUTPUT.png [SIZE]
//
// OUTPUT.png is written as 8-bit RGBA. SIZE defaults to 512. The drawing is a
// fixed vector construction — a full-bleed wine diagonal gradient, top-left
// glass highlight, inner rim and a cream W monogram — evaluated at 4x
// supersampling and box-downsampled. The launcher mask cuts the final shape,
// so the field reaches every edge. No third-party dependencies: the PNG
// encoder uses Node's zlib only.
//
// The geometry below is expressed in a 512-unit design space and scaled to
// SIZE, so only integer sizes are meaningful.
//
// Run through scripts/render-icon.sh for the product path and assertions.

import { writeFileSync } from 'node:fs';
import { pathToFileURL } from 'node:url';
import { deflateSync } from 'node:zlib';

const DESIGN = 512;
const SS = 4; // supersampling factor

// -- Design constants (512-unit space) ---------------------------------------

const GRADIENT_TOP = [0x8f, 0x35, 0x55];
const GRADIENT_BOTTOM = [0x6b, 0x23, 0x38];
// The artwork is full-bleed: the launcher mask cuts the shape, so the field
// carries the wine gradient to every edge. The rim sits inside the mask.
const RIM = { x0: 16, y0: 16, x1: 496, y1: 496, r: 100 };
const RIM_WIDTH = 3;
const RIM_COLOR = [0xff, 0xf2, 0xf0];
const RIM_ALPHA = 0.2;
const W_COLOR = [0xff, 0xf2, 0xf0];
// W centerline: four strokes through five points, stroked with half-width 17.
const W_POINTS = [[116, 152], [206, 360], [256, 232], [306, 360], [396, 152]];
const W_HALF_WIDTH = 17;

// -- Geometry ----------------------------------------------------------------

function roundedRectSdf(x, y, rect) {
  const cx = (rect.x0 + rect.x1) / 2;
  const cy = (rect.y0 + rect.y1) / 2;
  const hw = (rect.x1 - rect.x0) / 2 - rect.r;
  const hh = (rect.y1 - rect.y0) / 2 - rect.r;
  const qx = Math.abs(x - cx) - hw;
  const qy = Math.abs(y - cy) - hh;
  const outside = Math.hypot(Math.max(qx, 0), Math.max(qy, 0));
  const inside = Math.min(Math.max(qx, qy), 0);
  return outside + inside - rect.r;
}

function miterPoint(p, uPrev, uNext, h) {
  const nPrev = [-uPrev[1], uPrev[0]];
  const nNext = [-uNext[1], uNext[0]];
  const wx = h * (nNext[0] - nPrev[0]);
  const wy = h * (nNext[1] - nPrev[1]);
  const cross = uPrev[0] * uNext[1] - uPrev[1] * uNext[0];
  if (Math.abs(cross) < 1e-9) {
    return [p[0] + h * nPrev[0], p[1] + h * nPrev[1]];
  }
  const t = (wx * uNext[1] - wy * uNext[0]) / cross;
  return [p[0] + h * nPrev[0] + t * uPrev[0], p[1] + h * nPrev[1] + t * uPrev[1]];
}

function unit(dx, dy) {
  const len = Math.hypot(dx, dy);
  return [dx / len, dy / len];
}

// Outline of a stroked polyline with butt caps and miter joins.
function strokeOutline(points, halfWidth) {
  const left = [];
  const right = [];
  for (let i = 0; i < points.length; i++) {
    const p = points[i];
    const uPrev = i > 0 ?
      unit(p[0] - points[i - 1][0], p[1] - points[i - 1][1]) : null;
    const uNext = i < points.length - 1 ?
      unit(points[i + 1][0] - p[0], points[i + 1][1] - p[1]) : null;
    if (uPrev === null) {
      const n = [-uNext[1], uNext[0]];
      left.push([p[0] + halfWidth * n[0], p[1] + halfWidth * n[1]]);
      right.push([p[0] - halfWidth * n[0], p[1] - halfWidth * n[1]]);
    } else if (uNext === null) {
      const n = [-uPrev[1], uPrev[0]];
      left.push([p[0] + halfWidth * n[0], p[1] + halfWidth * n[1]]);
      right.push([p[0] - halfWidth * n[0], p[1] - halfWidth * n[1]]);
    } else {
      left.push(miterPoint(p, uPrev, uNext, halfWidth));
      right.push(miterPoint(p, uPrev, uNext, -halfWidth));
    }
  }
  return left.concat(right.reverse());
}

function pointInPolygon(polygon, x, y) {
  let inside = false;
  for (let i = 0, j = polygon.length - 1; i < polygon.length; j = i++) {
    const xi = polygon[i][0];
    const yi = polygon[i][1];
    const xj = polygon[j][0];
    const yj = polygon[j][1];
    if ((yi > y) !== (yj > y) &&
      x < ((xj - xi) * (y - yi)) / (yj - yi) + xi) {
      inside = !inside;
    }
  }
  return inside;
}

// -- Drawing -----------------------------------------------------------------

function lerp(a, b, t) {
  return a + (b - a) * t;
}

function mixColor(a, b, t) {
  return [lerp(a[0], b[0], t), lerp(a[1], b[1], t), lerp(a[2], b[2], t)];
}

// Returns an RGB triple for one point in design space (no alpha: the icon is
// fully opaque).
function shade(x, y, wOutline, wMinX, wMinY, wMaxX, wMaxY) {
  const t = Math.min(1, Math.max(0, (x + y) / (DESIGN * 2)));
  let color = mixColor(GRADIENT_TOP, GRADIENT_BOTTOM, t);
  // Top-left glass wash: strongest at the corner, gone past the diagonal.
  const wash = Math.max(0, 1 - (x + y - 120) / 330) * 0.14;
  if (wash > 0) color = mixColor(color, RIM_COLOR, wash);
  if (Math.abs(roundedRectSdf(x, y, RIM)) <= RIM_WIDTH / 2) {
    color = mixColor(color, RIM_COLOR, RIM_ALPHA);
  }
  if (x >= wMinX && x <= wMaxX && y >= wMinY && y <= wMaxY &&
    pointInPolygon(wOutline, x, y)) {
    color = W_COLOR;
  }
  return color;
}

function renderIcon(size) {
  const hi = size * SS;
  const designPerPixel = DESIGN / size;
  const out = Buffer.alloc(size * size * 4, 255);
  const wOutline = strokeOutline(W_POINTS, W_HALF_WIDTH);
  let wMinX = Infinity, wMinY = Infinity, wMaxX = -Infinity, wMaxY = -Infinity;
  for (const [px, py] of wOutline) {
    if (px < wMinX) wMinX = px;
    if (px > wMaxX) wMaxX = px;
    if (py < wMinY) wMinY = py;
    if (py > wMaxY) wMaxY = py;
  }

  const acc = new Float64Array(size * size * 3);
  for (let hy = 0; hy < hi; hy++) {
    const y = (hy + 0.5) * designPerPixel / SS;
    for (let hx = 0; hx < hi; hx++) {
      const x = (hx + 0.5) * designPerPixel / SS;
      const c = shade(x, y, wOutline, wMinX, wMinY, wMaxX, wMaxY);
      const di = ((hy / SS) | 0) * size + ((hx / SS) | 0);
      acc[di * 3] += c[0];
      acc[di * 3 + 1] += c[1];
      acc[di * 3 + 2] += c[2];
    }
  }

  const norm = SS * SS;
  for (let i = 0; i < size * size; i++) {
    out[i * 4] = Math.round(acc[i * 3] / norm);
    out[i * 4 + 1] = Math.round(acc[i * 3 + 1] / norm);
    out[i * 4 + 2] = Math.round(acc[i * 3 + 2] / norm);
    out[i * 4 + 3] = 255;
  }
  return out;
}

// -- PNG encoding -------------------------------------------------------------

const CRC_TABLE = (() => {
  const table = new Uint32Array(256);
  for (let n = 0; n < 256; n++) {
    let c = n;
    for (let k = 0; k < 8; k++) {
      c = (c & 1) ? 0xedb88320 ^ (c >>> 1) : c >>> 1;
    }
    table[n] = c >>> 0;
  }
  return table;
})();

function crc32(buf) {
  let c = 0xffffffff;
  for (let i = 0; i < buf.length; i++) {
    c = CRC_TABLE[(c ^ buf[i]) & 0xff] ^ (c >>> 8);
  }
  return (c ^ 0xffffffff) >>> 0;
}

function chunk(type, data) {
  const out = Buffer.alloc(12 + data.length);
  out.writeUInt32BE(data.length, 0);
  out.write(type, 4, 'ascii');
  data.copy(out, 8);
  out.writeUInt32BE(crc32(out.subarray(4, 8 + data.length)), 8 + data.length);
  return out;
}

export function encodePng(width, height, rgba) {
  const ihdr = Buffer.alloc(13);
  ihdr.writeUInt32BE(width, 0);
  ihdr.writeUInt32BE(height, 4);
  ihdr[8] = 8; // bit depth
  ihdr[9] = 6; // color type: RGBA
  ihdr[10] = 0; // deflate
  ihdr[11] = 0; // adaptive filtering
  ihdr[12] = 0; // no interlace
  const stride = width * 4;
  const raw = Buffer.alloc((stride + 1) * height);
  for (let y = 0; y < height; y++) {
    raw[y * (stride + 1)] = 0; // filter: none
    rgba.copy(raw, y * (stride + 1) + 1, y * stride, (y + 1) * stride);
  }
  return Buffer.concat([
    Buffer.from([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a]),
    chunk('IHDR', ihdr),
    chunk('IDAT', deflateSync(raw, { level: 9 })),
    chunk('IEND', Buffer.alloc(0))
  ]);
}

export { renderIcon, DESIGN };

// -- CLI ----------------------------------------------------------------------

if (import.meta.url === pathToFileURL(process.argv[1]).href) {
  const out = process.argv[2];
  const size = process.argv[3] ? Number(process.argv[3]) : DESIGN;
  if (!out || !Number.isInteger(size) || size <= 0) {
    console.error('usage: render-icon.mjs OUTPUT.png [SIZE]');
    process.exit(2);
  }
  const rgba = renderIcon(size);
  const png = encodePng(size, size, rgba);
  writeFileSync(out, png);
  console.log(`[render-icon] wrote ${out} (${size}x${size}, ${png.length} bytes)`);
}

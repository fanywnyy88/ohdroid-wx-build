// SPDX-License-Identifier: GPL-2.0-or-later
export interface DisplayExtent {
  width: number;
  height: number;
}

// DRM's CVT modes round the horizontal resolution down to an eight-pixel cell.
export function displayExtent(width: number, height: number): DisplayExtent {
  const scale = Math.min(1, 4096 / Math.max(width, height));
  return {
    width: Math.max(64, Math.floor(width * scale / 8) * 8),
    height: Math.max(64, Math.floor(height * scale))
  };
}

export function unpackDisplayExtent(value: number): DisplayExtent {
  return { width: value >>> 16, height: value & 0xffff };
}

export class DesktopResize {
  private width: number = 0;
  private height: number = 0;
  private sentWidth: number = 0;
  private sentHeight: number = 0;
  private sendAfter: number = 0;

  begin(width: number, height: number): void {
    this.width = this.sentWidth = width;
    this.height = this.sentHeight = height;
    this.sendAfter = 0;
  }

  note(width: number, height: number): void {
    if (this.width === width && this.height === height) return;
    this.width = width;
    this.height = height;
    this.defer();
  }

  defer(): void {
    this.sendAfter = Date.now() + 250;
  }

  flush(resize: (width: number, height: number) => number): void {
    const now = Date.now();
    if (now < this.sendAfter || this.width <= 0 || this.height <= 0 ||
      (this.width === this.sentWidth && this.height === this.sentHeight)) return;
    if (resize(this.width, this.height) === 0) {
      this.sentWidth = this.width;
      this.sentHeight = this.height;
    } else {
      this.sendAfter = now + 250;
    }
  }
}

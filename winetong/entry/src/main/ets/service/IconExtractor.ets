// Program icon extraction for WineTong (Task M2-3). HAP-local by the
// architecture rule: this service opens the executable in the app sandbox,
// walks its PE icon resource with the pure parser (PeIconParser.ets, sliced
// reads only) and hands the decoded image to the library and files pages.
// There is no guest round-trip anywhere on this path.
//
// Result contract: extractIcon resolves null on EVERY failure (missing or
// non-PE file, no icon resource, parse error, oversize resource, decode
// failure, cache trouble) and never rejects — callers render the default
// icon and simply re-request on their next load. Parsing is never done
// synchronously at row-build time: views call extractIcon from their load
// flow, dedupe happens both here (one in-flight promise per cache key) and
// in the view's scheduled set.
//
// Cache (extract-once semantics): one PNG per key under cacheDir/icons.
// The key is the djb2 hash of path + size + mtime (iconCacheKey), so a
// replaced executable lands on a new key instead of showing a stale icon.
// Cache hits skip the PE walk entirely and only decode. The directory is
// the system-clearable cache area — icons are derived display data, not
// library schema — and is bounded: after each successful write the pruner
// drops the oldest files beyond MAX_CACHE_FILES (LRU by cache-file mtime;
// write order makes the fresh icon the newest). A corrupt or half-written
// cache entry fails its decode, is deleted and re-extracted on the spot.
//
// Decode path: the bytes are always a complete PNG (Vista+ icons verbatim;
// DIB icons re-encoded by encodePngRgba), decoded with
// image.createImageSource(bytes).createPixelMap(). Working from a PNG
// avoids the channel-order pitfall of building a PixelMap from a raw RGBA
// buffer, which the WineHua reference had to compensate with an R/B swap.
//
// Candidate preference and the resource walk are adapted from the WineHua
// reference implementation: project WineHua, commit
// b55b2f57c1eba557206086050af1f2af22b6b0f8, path
// entry/src/main/ets/service/IconExtractor.ets, license LGPL-2.1 (see
// PeIconParser.ets).
import { fileIo } from '@kit.CoreFileKit';
import { image } from '@kit.ImageKit';
import { common } from '@kit.AbilityKit';
import { hilog } from '@kit.PerformanceAnalysisKit';
import { SliceReader, PeIconPayload, RgbaImage, readPeIcon, dibToRgba, encodePngRgba,
  iconCacheKey, isPngPayload } from './PeIconParser';

const DOMAIN: number = 0;
const TAG: string = 'WineTongIcon';

// Cache directory below the context's cacheDir; bounded file count. 64
// icons of a few dozen KiB each stay far below a megabyte budget.
const CACHE_DIR_NAME: string = 'icons';
const MAX_CACHE_FILES: number = 64;
// A cache file larger than this cannot come from one of our icons.
const MAX_CACHE_FILE_BYTES: number = 4 * 1024 * 1024;

// One extracted icon. width/height are the decoded image dimensions from
// the pixel map info; the views scale into their row with objectFit.
export interface ImagePixelData {
  pixelMap: image.PixelMap;
  width: number;
  height: number;
}

// One in-flight extraction per cache key; a repeated request (row rebuilt
// while an extraction runs) awaits the same promise instead of re-parsing.
const inFlight: Map<string, Promise<ImagePixelData | null>> = new Map();
// Session-lifetime memo of keys that failed extraction: repeated view loads
// must not re-walk a non-PE file over and over. Bounded by the number of
// distinct executables touched this session; dropped when the app dies.
const failedKeys: Set<string> = new Set();

// Extracts the program icon of the file at absPath. Resolves null on any
// failure (the default icon stays); never throws, never rejects.
export function extractIcon(context: common.Context, absPath: string): Promise<ImagePixelData | null> {
  let key: string;
  try {
    const stat = fileIo.statSync(absPath);
    key = iconCacheKey(absPath, Number(stat.size), Math.floor(Number(stat.mtime)));
  } catch (_) {
    // File gone or unreadable: not an extraction failure worth memoizing —
    // the file may come back and a re-request should retry the stat.
    return Promise.resolve<ImagePixelData | null>(null);
  }
  if (failedKeys.has(key)) {
    return Promise.resolve<ImagePixelData | null>(null);
  }
  const running = inFlight.get(key);
  if (running !== undefined) {
    return running;
  }
  const task = extractByKey(context, absPath, key);
  inFlight.set(key, task);
  const settle = (): void => {
    inFlight.delete(key);
  };
  task.then(settle, settle);
  return task;
}

async function extractByKey(context: common.Context, absPath: string,
  key: string): Promise<ImagePixelData | null> {
  const dir = context.cacheDir + '/' + CACHE_DIR_NAME;
  try {
    const cached = readCacheBytes(dir, key);
    if (cached !== null) {
      const icon = await decodePng(cached);
      if (icon !== null) {
        return icon;
      }
      // Half-written or stale cache entry: drop it and fall through to a
      // fresh extraction (self-healing after a mid-write process death).
      removeCacheFile(dir, key);
    }
    const payload = readIconPayload(absPath);
    if (payload === null) {
      failedKeys.add(key);
      hilog.info(DOMAIN, TAG, 'No icon resource for %{public}s', absPath);
      return null;
    }
    const png = payload.isPng ? payload.data : encodeDib(payload.data);
    if (png === null) {
      failedKeys.add(key);
      hilog.info(DOMAIN, TAG, 'Icon payload undecodable for %{public}s', absPath);
      return null;
    }
    // Cache trouble (disk full) must not cost the icon: render un-cached.
    writeCacheBytes(dir, key, png);
    const icon = await decodePng(png);
    if (icon === null) {
      failedKeys.add(key);
      hilog.warn(DOMAIN, TAG, 'PNG decode failed for %{public}s', absPath);
      return null;
    }
    pruneCache(dir);
    return icon;
  } catch (error) {
    failedKeys.add(key);
    hilog.warn(DOMAIN, TAG, 'Icon extraction failed %{public}s: %{public}s', absPath,
      JSON.stringify(error));
    return null;
  }
}

// DIB payload → RGBA → standalone PNG (see PeIconParser.ets).
function encodeDib(data: ArrayBuffer): ArrayBuffer | null {
  const rgba: RgbaImage | null = dibToRgba(data);
  if (rgba === null) {
    return null;
  }
  return encodePngRgba(rgba.pixels, rgba.width, rgba.height);
}

// Opens the executable and runs the pure walk with a fileIo-backed slice
// reader. The fd closes on every path; read failures inside the walk return
// null there and never escape this function.
function readIconPayload(absPath: string): PeIconPayload | null {
  let fd = -1;
  try {
    fd = fileIo.openSync(absPath, fileIo.OpenMode.READ_ONLY).fd;
    const reader: SliceReader = (offset: number, length: number): ArrayBuffer | null => {
      try {
        if (length <= 0) {
          return null;
        }
        const buf = new ArrayBuffer(length);
        const read = fileIo.readSync(fd, buf, { offset: offset, length: length });
        return read >= length ? buf : null; // a short read is a truncated file
      } catch (_) {
        return null;
      }
    };
    return readPeIcon(reader);
  } catch (_) {
    return null;
  } finally {
    if (fd >= 0) {
      try {
        fileIo.closeSync(fd);
      } catch (_) {
      }
    }
  }
}

// Decodes PNG bytes through the image framework. The source releases after
// the decode; the pixel map stays valid independently.
async function decodePng(bytes: ArrayBuffer): Promise<ImagePixelData | null> {
  try {
    const source = image.createImageSource(bytes);
    try {
      const pixelMap = await source.createPixelMap();
      const info = await pixelMap.getImageInfo();
      return { pixelMap: pixelMap, width: info.size.width, height: info.size.height };
    } finally {
      try {
        await source.release();
      } catch (_) {
      }
    }
  } catch (_) {
    return null;
  }
}

// -- Cache directory helpers -------------------------------------------------

function readCacheBytes(dir: string, key: string): ArrayBuffer | null {
  const path = dir + '/' + key + '.png';
  let fd = -1;
  try {
    const size = Number(fileIo.statSync(path).size);
    if (size <= 0 || size > MAX_CACHE_FILE_BYTES) {
      return null;
    }
    fd = fileIo.openSync(path, fileIo.OpenMode.READ_ONLY).fd;
    const buf = new ArrayBuffer(size);
    const read = fileIo.readSync(fd, buf);
    return read === size ? buf : null;
  } catch (_) {
    return null;
  } finally {
    if (fd >= 0) {
      try {
        fileIo.closeSync(fd);
      } catch (_) {
      }
    }
  }
}

// mkdirSync throws when the directory already exists (the WineHua reference
// documents the same behavior), so the race between the access check and
// the mkdir must fall back to an existence re-check rather than fail the
// extraction — parallel first-time extractions create the dir together.
function ensureCacheDir(dir: string): boolean {
  try {
    if (fileIo.accessSync(dir)) {
      return true;
    }
  } catch (_) {
  }
  try {
    fileIo.mkdirSync(dir, true);
    return true;
  } catch (_) {
    try {
      return fileIo.accessSync(dir);
    } catch (_) {
      return false;
    }
  }
}

function writeCacheBytes(dir: string, key: string, bytes: ArrayBuffer): boolean {
  if (!ensureCacheDir(dir)) {
    return false;
  }
  let fd = -1;
  try {
    fd = fileIo.openSync(dir + '/' + key + '.png',
      fileIo.OpenMode.READ_WRITE | fileIo.OpenMode.CREATE | fileIo.OpenMode.TRUNC).fd;
    fileIo.writeSync(fd, bytes);
    return true;
  } catch (_) {
    return false;
  } finally {
    if (fd >= 0) {
      try {
        fileIo.closeSync(fd);
      } catch (_) {
      }
    }
  }
}

function removeCacheFile(dir: string, key: string): void {
  try {
    fileIo.unlinkSync(dir + '/' + key + '.png');
  } catch (_) {
  }
}

// Keeps the cache bounded: drops the oldest entries beyond MAX_CACHE_FILES
// (LRU by cache-file mtime; the just-written icon is the newest). Called
// after each successful extraction; failures here only cost cache space.
function pruneCache(dir: string): void {
  let names: string[] = [];
  try {
    names = fileIo.listFileSync(dir);
  } catch (_) {
    return;
  }
  if (names.length <= MAX_CACHE_FILES) {
    return;
  }
  const stamps: CacheStamp[] = [];
  for (const name of names) {
    try {
      stamps.push({ name: name, mtime: Number(fileIo.statSync(dir + '/' + name).mtime) });
    } catch (_) {
    }
  }
  stamps.sort((a: CacheStamp, b: CacheStamp): number => a.mtime - b.mtime);
  let excess = stamps.length - MAX_CACHE_FILES;
  for (const stamp of stamps) {
    if (excess <= 0) {
      break;
    }
    try {
      fileIo.unlinkSync(dir + '/' + stamp.name);
      excess -= 1;
    } catch (_) {
    }
  }
}

interface CacheStamp {
  name: string;
  mtime: number;
}

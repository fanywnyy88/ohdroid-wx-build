// Pure build-manifest model for the About page. winetong/scripts/stage.sh
// records four facts about the packaged build into
// resources/rawfile/winetong-build.json and the app reads them back verbatim:
// there is no runtime inference anywhere (the former permission-scan and
// image-filename branches are gone). No imports — the host transpile test
// (tests/build-manifest-test.mjs) runs this exact shipped source.

// The four fields stage.sh records. All are plain build-time identifiers;
// there is no timestamp, so identical inputs still produce identical builds.
export interface BuildManifest {
  // Execution backend the package was built for: 'gadget' | 'fex' (same
  // worker scan that writes the stage's x86-engine.txt).
  engine: string;
  // Ubuntu series the guest media was built from, e.g. '26.04' (recorded
  // from the media's own package inventory, not parsed from any filename).
  ubuntu_series: string;
  // First 16 hex digits of the packaged disk image's SHA256SUMS entry.
  media_sha256_16: string;
  // Worker build input tag, e.g. 't1-cleanup' (worker directory name without
  // the shared product-worker- prefix).
  worker: string;
}

// Pure manifest parse and validation: text in, manifest or null out. Every
// known field must match the recorded shape or the WHOLE manifest is
// rejected — the caller then shows its honest fallback (the dev label)
// instead of a partial or guessed identity. Unknown extra JSON keys are
// ignored, so a future schema can add fields without breaking older apps.
// Pure.
export function buildManifestFromText(text: string): BuildManifest | null {
  let parsed: BuildManifest;
  try {
    parsed = JSON.parse(text) as BuildManifest;
  } catch (_) {
    return null;
  }
  if (parsed === null || parsed === undefined || typeof parsed !== 'object' ||
    Array.isArray(parsed)) {
    return null;
  }
  if (typeof parsed.engine !== 'string' || typeof parsed.ubuntu_series !== 'string' ||
    typeof parsed.media_sha256_16 !== 'string' || typeof parsed.worker !== 'string') {
    return null;
  }
  if (parsed.engine !== 'gadget' && parsed.engine !== 'fex') {
    return null;
  }
  // Series as stage.sh records it (NN.NN, e.g. 26.04).
  if (parsed.ubuntu_series.match(/^[0-9][0-9]\.[0-9][0-9]$/) === null) {
    return null;
  }
  if (parsed.media_sha256_16.match(/^[0-9a-f]{16}$/) === null) {
    return null;
  }
  if (parsed.worker.match(/^[A-Za-z0-9._-]{1,64}$/) === null) {
    return null;
  }
  return parsed;
}

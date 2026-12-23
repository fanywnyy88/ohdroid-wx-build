// Packaged and media identity for the About page: the app version from the
// bundle, the execution backend and the guest Ubuntu series from the build
// manifest stage.sh installs into the HAP rawfile (winetong-build.json; see
// BuildManifest.ets for the field shapes), and the guest disk identity.
// Nothing here infers a value: a build without a manifest (direct hvigor dev
// builds skip stage.sh) reports no backend and no series — the About page
// renders its "dev build" label instead, and no fallback guesses from
// permissions or filenames (both former inference branches are gone).
import { common, bundleManager } from '@kit.AbilityKit';
import { fileIo } from '@kit.CoreFileKit';
import { hilog } from '@kit.PerformanceAnalysisKit';
import { util } from '@kit.ArkTS';
import { BuildManifest, buildManifestFromText } from './BuildManifest';
import { GUEST_IMAGE_FILE } from './GuestImage';

const DOMAIN: number = 0;
const TAG: string = 'WineTongAbout';
// Guest ext4 image name and location, mirroring the product branch of
// app/entry/src/main/cpp/shell_worker.cpp (filesDir + this name; the media
// build contract pins the name). The file's logical size is the guest disk
// capacity — the worker expands the image to exactly this size. The name
// carries no display identity: the Ubuntu series comes from the build
// manifest. The constant itself lives in GuestImage.ets, shared with the
// session controller's reset path.
// Build manifest packaged by winetong/scripts/stage.sh into the rawfile.
const BUILD_MANIFEST_FILE: string = 'winetong-build.json';

// Package identity in one synchronous bundle read: bundleName for the log
// export header, versionName for the About page, engine from the packaged
// build manifest. Unknown fields render as dashes; nothing here guesses.
export interface AppIdentity {
  bundleName: string;
  versionName: string;
  // 'gadget' | 'fex' | '' ('' = this package carries no build manifest, or
  // the bundle query failed; the About page distinguishes the two via the
  // manifest read and renders the dev label or a dash).
  engine: string;
}

// Reads the packaged build manifest strictly: a missing rawfile, undecodable
// bytes or any field outside its recorded shape yields null. Null means "no
// manifest" — callers render the dev label and never substitute an inferred
// value.
export function readBuildManifest(context: common.Context): BuildManifest | null {
  try {
    const bytes = context.resourceManager.getRawFileContentSync(BUILD_MANIFEST_FILE);
    const manifest = buildManifestFromText(util.TextDecoder.create('utf-8').decodeToString(bytes));
    if (manifest === null) {
      hilog.warn(DOMAIN, TAG, 'Build manifest missing or rejected');
    }
    return manifest;
  } catch (error) {
    // Direct hvigor dev builds skip stage.sh and carry no manifest; that is
    // the expected path here, not an error.
    hilog.info(DOMAIN, TAG, 'No build manifest in this package (dev build): %{public}s',
      JSON.stringify(error));
    return null;
  }
}

export function appIdentity(context: common.Context): AppIdentity {
  const manifest = readBuildManifest(context);
  try {
    const info = bundleManager.getBundleInfoForSelfSync(
      bundleManager.BundleFlag.GET_BUNDLE_INFO_DEFAULT);
    const identity: AppIdentity = {
      bundleName: info.name,
      versionName: info.versionName,
      engine: manifest !== null ? manifest.engine : ''
    };
    return identity;
  } catch (error) {
    hilog.error(DOMAIN, TAG, 'Bundle info query failed: %{public}s', JSON.stringify(error));
    const unknown: AppIdentity = { bundleName: '', versionName: '', engine: '' };
    return unknown;
  }
}

// Guest disk total capacity in bytes; -1 when the image is not prepared yet
// (before the first session start expanded it into filesDir).
export function guestDiskTotalBytes(context: common.Context): number {
  try {
    return fileIo.statSync(context.filesDir + '/' + GUEST_IMAGE_FILE).size;
  } catch (_) {
    return -1;
  }
}

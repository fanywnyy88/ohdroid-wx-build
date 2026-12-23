# Graphics product and diagnostic assembly

These scripts build the signed gadget products, the optional WineTong FEX
product and the diagnostic assemblies from fixed inputs. They implement the
build and test assembly milestone of the graphics support plan and leave the
device runs to the per-product acceptance procedures.

The directory is named for its function. Milestone labels stay in the plan
document and do not become long-lived names in the repository.

## Requirements

- HarmonyOS NDK and `DEVECO_SDK_HOME` (hvigor needs both).
- `HVIGORW` and `OHPM`; the DevEco command-line wrappers work.
- Meson >= 1.4 when the libslirp prefix is rebuilt. GLib 2.90.1 requires it.
  The system Meson on the current build machine is 1.3.1; install a newer one
  and put it first on `PATH`, for example
  `python3 -m pip install --user meson==1.8.5`. If GitHub release downloads
  are unavailable, pass `--network-subprojects` with the extracted
  `pcre2-10.46`, `proxy-libintl-0.5` and `libffi-3.5.2` trees;
  `--slirp-prefix` reuses an already verified prefix instead.
- Passwordless `sudo -n` for the guest disk images.
- For diagnostics, an llvm-mingw bin directory providing
  `x86_64-w64-mingw32-clang` and `i686-w64-mingw32-clang`.

The x86 Linux tree is replayed inside the work root with
`prepare-x86-source.sh` from the prepared AArch64 checkout. The renderer and
libslirp prefixes are rebuilt there too. The WineTong media and math prefix are
fixed prebuilt inputs; the FEX root is only needed with `--with-fex`. Pass
their stable paths and let the manifest record their hashes. Signing material
stays local and is never printed.

## Products

```sh
kernel_work="$PWD/.build/kernel/mainline-6.18/$(cat kernel/mainline-6.18/kernarium.rev)"
bash scripts/graphics-acceptance/build-products.sh \
    --work-root .build/graphics-acceptance \
    --ndk "$DEVECO_SDK_HOME/default/openharmony/native" \
    --kernarium .temp/Kernarium \
    --arm64-linux "$kernel_work/linux-ohos-check" \
    --linux-checkout "$kernel_work/linux" \
    --network-subprojects .build/network-subprojects \
    --winetong-media .build/winetong/product-media \
    --winetong-math .build/winetong/inputs/math/prefix \
    --ulix-signing ulix/.local/agc-signing.json \
    --winetong-signing winetong/.local/agc-signing.json \
    --sign-tool "$DEVECO_SDK_HOME/default/openharmony/toolchains/lib/hap-sign-tool.jar"
```

FEX is optional. Add `--winetong-fex .build/winetong/inputs/fex --with-fex
--winetong-fex-signing winetong/.local/fex-signing.json`. The FEX profile must
carry the writable-code permission; the gadget profile does not.

The work root is deleted and recreated on every run. A directory without the
`.graphics-acceptance-work` marker is refused, so a mistyped path cannot be
erased. The run builds the shared renderer prefix (Venus plus the pinned vrend
chain), the libslirp prefix, both kernels, the Ulix Debian disk, and the two
signed gadget HAPs (plus FEX with `--with-fex`), then verifies pairing, ELF
machines, HAP rawfile hashes, the eight DXVK 2.6.2 DLL hashes and each HAP
signature.

Outputs under the work root:

- `artifacts/ulix-gadget.hap`, `artifacts/winetong-gadget.hap`; with
  `--with-fex`, `artifacts/winetong-fex.hap`
- `artifacts/ulix-debian.img.gz`, `artifacts/winetong-ubuntu-amd64.img.gz`
- `manifest.tsv`, `build-record.txt`, `SHA256SUMS`, `verify/`

## Diagnostics

```sh
bash scripts/graphics-acceptance/build-diagnostics.sh \
    --work-root .build/graphics-acceptance \
    --ndk "$DEVECO_SDK_HOME/default/openharmony/native" \
    --kernarium .temp/Kernarium \
    --busybox "$BUSYBOX_DEB" \
    --winetong-media .build/winetong/product-media-cwd \
    --mingw-bin .build/winetong/host-tools/llvm-mingw-20261020-ucrt-ubuntu-22.04-aarch64/bin \
    --ulix-signing ulix/.local/agc-signing.json \
    --winetong-signing winetong/.local/agc-signing.json \
    --sign-tool "$DEVECO_SDK_HOME/default/openharmony/toolchains/lib/hap-sign-tool.jar"
```

This reuses the product kernels, workers and prefixes. It builds the ARM64
Wayland/Venus probe disk (1536 MiB, the diagnostic session size) and a Ulix HAP that
boots a fresh `ulix-wayland-probe.img` on every app process start. The diagnostic
frontend attaches the display when Weston reports readiness. The diagnostic HAP
shares the product bundle name, so reinstall the product HAP after testing to
return to its existing Debian disk. Use a debug profile that authorizes the Pad.

The script also copies the WineTong product rootfs, adds the PE32/PE32+ desktop and
swapchain probes, repacks the WineTong media, and builds the gadget diagnostic
HAP. The output includes `diagnostics/manifest.tsv`,
`diagnostics/differences.txt` and a second signature verification pass.

## WineTong DXVK swapchain on Pad

Use the Wine 11 product media and its matching Gadget kernel and worker. The
swapchain build keeps the official DXVK 2.6.2 DLLs and verifies all eight hashes.
It stages a session hook in the test media and builds a debug HAP with a separate
guest disk, C drive and library. The hook runs the two PE architectures and
four D3D levels after the Wine desktop is ready.

```sh
bash winetong/tests/stage-swapchain-media.sh "$PRODUCT_MEDIA" "$RUN_DIR/media" "$MINGW_BIN"
bash winetong/tests/build-swapchain-hap.sh "$VMLINUX" "$WORKER" "$RUN_DIR/media" \
    "$PAD_SIGNING" "$RUN_DIR/winetong-swapchain.hap"
```

After installing the diagnostic HAP and opening the app on the Pad, start a
Hilog capture filtered to its process. Start `capture-swapchain-evidence.py`
in Gadget mode before tapping Start engine. The collector records the window,
resize, fullscreen and restored frames for every case. Review the 32 images
against the guest color records. If a transition leaves a previous phase's
color on screen, use `--capture-delay 4.75` with a separate image directory to
check the settled frame. Restore the regular HAP and exercise its app launch
path separately.

## Ulix native presentation and PRIME on Pad

Use the M2 ARM64 Gadget kernel, worker and Pad signing configuration. The
Wayland media builder can reuse the checked Debian packages from a previous
build through `UML_WAYLAND_DEB_CACHE`.

```sh
bash tools/rootfs/wayland-probe/build-disk.sh --wsi-lifecycle "$BUSYBOX_DEB" "$RUN_DIR/wsi"
bash tools/rootfs/wayland-probe/build-disk.sh --prime-readers "$VIRGL_SOURCE" \
    "$BUSYBOX_DEB" "$RUN_DIR/prime"
```

Stage the chosen `disk/wayland-probe.img.gz` through `ulix/scripts/stage.sh`
and apply `ulix/tests/wayland-diagnostic.patch` to the staging directory before
building and signing. The patch provides an independent, freshly seeded disk.

The WSI fixture runs ten rounds on Weston and starts a Virgl OpenGL window
alongside it. `wsi/media/build/venus-wsi-xcb` runs the same sequence under
Xfce. Start it with the installed Venus ICD while `glxgears` runs in a second
window. Each round opens a new surface, presents three distinguishable colors
while growing and restoring the swapchain, then destroys the surface.
Collect a screenshot at each `UML_WSI_LIFECYCLE_FRAME` marker and check the
target color outside the title bar and the exposed desktop around it. Move
Ulix to the background and open it again during one round. Record the app PID
before and after the transition together with the resumed frame.

The fixture uses one present semaphore per image and waits for submitted GPU
work before retiring a swapchain. Use presentation fences in a separate test
when checking completion of each present operation. [Vulkan swapchain semaphore reuse](https://docs.vulkan.org/guide/latest/swapchain_semaphore_reuse.html)

The PRIME fixture runs three independent passes of 64 frames against two
Virgl readers. Capture FD, DMA-BUF and GPU memory counters after
`UML_PRIME_READERS_CHECK_BEGIN` and at each `UML_PRIME_READERS_DRAINED` marker.
The OpenGL background stays active for each sample. Restore the regular Ulix
HAP after the diagnostic session.

For the recovery and resource-response run, prepare a diagnostic kernel and
serve both fixtures from the same disk.

```sh
bash tools/rootfs/venus-probe/build-prime-trace-kernel.sh \
    "$LINUX_CHECKOUT" "$OHOS_NDK" "$RUN_DIR/prime-trace"
bash tools/rootfs/wayland-probe/build-disk.sh --wsi-recovery "$VIRGL_SOURCE" \
    "$BUSYBOX_DEB" "$RUN_DIR/recovery"
python3 -B tools/rootfs/venus-probe/check-prime-responses.py "$HILOG" > "$RUN_DIR/prime-responses.tsv"
```

Package `prime-trace/kernel/vmlinux` with the regular Gadget worker and the
recovery disk. The trace is applied in a detached Linux worktree using the
product kernel configuration and records the response seen by the guest. The
validator pairs create and unref responses by resource ID for every PRIME run.
The Wayland recovery fixture holds an acquired image, retires its swapchain
with a same-size replacement, then records the actual late-present result.
This sequence keeps both buffers consistent with the acknowledged Wayland
configure. The Vulkan API allows presenting an already acquired image after
the old swapchain is retired and Mesa 25.0.7 can reject that operation with
`VK_ERROR_OUT_OF_DATE_KHR`. [Vulkan WSI](https://docs.vulkan.org/spec/latest/chapters/VK_KHR_surface/wsi.html) · [Mesa 25.0.7 source](https://archive.mesa3d.org/mesa-25.0.7.tar.xz)

In Xfce, run `recovery/media/build/venus-wsi-xcb --recovery` with the installed
Venus ICD to present using the old chain after resize. Capture the old frame
if it was accepted, the single frame at `UML_WSI_LIFECYCLE_FIRST`, and the
later frames at `UML_WSI_LIFECYCLE_FRAME`. The first frame uses a distinct
color and remains on screen for two seconds before the fixture submits again.
Start the collector before the guest fixture to capture the first frame. It
reassembles guest console lines split across Ulix Hilog entries.

```sh
python3 -B tools/rootfs/venus-probe/capture-wsi-recovery.py wayland "$HILOG" "$RUN_DIR/screens" \
    --target "$PAD_TARGET" --hdc "$HDC"
```

## M5 presentation timing on Pad

Build the ARM64 and x86 Gadget workers with the product kernel contracts,
renderer, network and math prefixes. Apply the timing patch to an isolated
source archive before invoking the usual worker builders. Use an absolute
`RUN_DIR` path. Stage regular guest
media in both HAPs. Apply the frontend hunk to the staged Ulix project so that
the app logs when F9 has been forwarded to the guest.

```sh
PATCH="$PWD/scripts/graphics-acceptance/scanout-perf.patch"
mkdir -p "$RUN_DIR/profile-source"
git archive HEAD | tar -x -C "$RUN_DIR/profile-source"
(cd "$RUN_DIR/profile-source" && GIT_CEILING_DIRECTORIES="$RUN_DIR" git apply --unidiff-zero "$PATCH")
bash "$RUN_DIR/profile-source/ulix/scripts/build-gadget-worker.sh" \
    "$KERNARIUM" "$NDK" "$RUN_DIR/ulix-worker" "$ARM64_CONTRACT" "$VIRGL_PREFIX" "$SLIRP_PREFIX"
bash "$RUN_DIR/profile-source/winetong/scripts/build-worker.sh" \
    "$KERNARIUM" "$NDK" "$RUN_DIR/winetong-worker" "$X86_CONTRACT" "$VIRGL_PREFIX" "$SLIRP_PREFIX" "$MATH_PREFIX" gadget

ULIX_STAGE_EXECUTION=gadget bash ulix/scripts/stage.sh "$RUN_DIR/ulix-stage" \
    "$ARM64_VMLINUX" "$RUN_DIR/ulix-worker/worker/libuml_shell_worker.so" "$ULIX_DISK"
(cd "$RUN_DIR/ulix-stage" && GIT_CEILING_DIRECTORIES="$RUN_DIR" \
    git apply --unidiff-zero --include=runtime/frontend/desktop_session.cpp "$PATCH")
WINETONG_STAGE_EXECUTION=gadget bash winetong/scripts/stage.sh "$RUN_DIR/winetong-stage" \
    "$X86_VMLINUX" "$RUN_DIR/winetong-worker/worker/libuml_shell_worker.so" "$WINETONG_MEDIA"
```

Sign the staged HAPs with the Pad debug profiles. Save the source revision,
worker Build IDs and verified HAP, kernel and disk hashes. Compare the guest
payload hashes with those of the regular HAPs. Restore the regular HAPs after
the tests.

Build `ulix-xcb-perf.c` inside Debian ARM64 using `cc -O2 -Wall -Wextra
scripts/graphics-acceptance/ulix-xcb-perf.c -o ulix-xcb-perf $(pkg-config --cflags
--libs xcb)`. Run it three times in the foreground on Xfce with arguments
`1`, `2`, `3`, directing stdout to `run-1.jsonl`, `run-2.jsonl`,
`run-3.jsonl`. After each `begin` of the `key` scene, inject ten F9 presses
with `hdc shell uitest uiInput keyEvent 2098`. Wait for the next sample between
presses. Take snapshots in the small and large scenes and after each F9 in a
separate visual pass.

For WineTong, use `winetong/tests/build-gpu-stack-probe.sh` with the matching MinGW toolchain.
Copy `gpu-stack-probe-x86_64.exe` to `Z:\WT-M5-probe.exe` and compile
`gpu-stack-baseline.c` with the same x86_64 compiler and `-O2`. Use a fresh
`-DM5_COMPILE_SEED=...` range for each new campaign to avoid reusing the
same cached shaders. Launch the resulting `00-M5.exe` from the app's Downloads
view with DXVK enabled. Collect `Z:\m5-winetong-{1,2,3}.jsonl` as
`run-{1,2,3}.jsonl`. The launcher runs three child workloads, with 1 second
warm-up and 5 seconds of measurement per visible phase, then times 64 shaders
at first use and again in the same process. Capture the three visible phases
and confirm that the upload phase contains the textured triangle.

For each product, capture its Hilog with epoch timestamps in
`$RUN_DIR/<product>-host.log`. Record the device's `graphic` Hitrace with
`--trace_clock mono --trace_begin -b65536` for the three runs and retrieve
the output of `--trace_finish -o /data/local/tmp/m5-frames.trace`. Check that
each run is covered by the trace before comparing the stages. For example:

```sh
python3 -B scripts/graphics-acceptance/report-m5.py "$RUN_DIR" ulix "$RUN_DIR/ulix" \
    "$RUN_DIR/ulix-frames.trace" > "$RUN_DIR/ulix-m5.tsv"
python3 -B scripts/graphics-acceptance/report-m5.py "$RUN_DIR" winetong "$RUN_DIR/winetong" \
    "$RUN_DIR/winetong-frames.trace" > "$RUN_DIR/winetong-m5.tsv"
```

A successful EGL swap, a RenderService buffer acquisition and a guest
Present completion are separate measurements. The reporter pairs
`DoFlushBuffer` inside the swap interval with RenderService's acquisition of
the same queue ID and buffer sequence. Input latency starts when the frontend
forwards F9. The traces stop at RenderService acquisition. Compare snapshots
separately to establish visible output. The EGL stage timings are elapsed
times on the calling CPU thread.

## WineTong uploads and M6 scanout measurements

Run the upload fixture on the regular WineTong Gadget HAP with DXVK 2.6.2.
Compile and copy the PE to the app's Downloads directory, then launch it
from that view. The fixture writes `Z:\m6-upload.tsv`. Check Hilog for the
actual DXVK version and Venus adapter, and check the TSV for a `done` row.

```sh
"$WINETONG_PE64_CC" -std=c11 -O2 -Wall -Wextra -Werror \
    winetong/tests/gpu-upload-breakdown.c -o "$RUN_DIR/00-M6-upload.exe" -ld3d11
python3 -B scripts/graphics-acceptance/report-upload-damage.py upload "$RUN_DIR/winetong-upload.tsv"
```

Each size runs three passes of 24 samples after warm-up. The fixture compares
ordinary guest RAM copies with writes to a mapped D3D11 staging texture.
It times immediate updates with the previous transfer already complete,
deferred updates with explicit command list execution, and a burst of
immediate updates. API submission and event completion have separate timings.
The completion clock includes guest polling and measures the pending work
after Flush returns. Thread CPU time is coarse and useful for aggregate checks
of the longer stages. A staging texture is a control for mapped writes, and
the Vulkan memory type used by DXVK's internal upload slice requires its own
measurement.

For scanout, apply `scanout-damage-timer.patch` with `git apply` to the isolated
source archive from the M5 Ulix worker steps. Build and sign the Ulix
diagnostic HAP with its regular kernel, frontend, and disk. The patch logs the rectangle from each
accepted Virgl `RESOURCE_FLUSH`. It queries GPU time for the cache-store blit
and the cache-to-window blit. Queries become available on later frames.
Samples spanning a disjoint clock event are discarded. A separate sparse
sample uses an idle GL context and measures elapsed time through
`glFinish` immediately after the blit. This measures completion including
CPU submission and synchronization overhead.
[Khronos timer queries](https://registry.khronos.org/OpenGL/extensions/EXT/EXT_disjoint_timer_query.txt)

Run `ulix-xcb-perf` as in M5 with arguments `1 --no-key`, `2 --no-key`,
and `3 --no-key`. Capture Ulix Hilog with epoch timestamps and save the
guest JSONL files as `run-1.jsonl` through `run-3.jsonl`. Restore the regular
Ulix HAP after testing.

```sh
python3 -B scripts/graphics-acceptance/report-upload-damage.py scanout "$RUN_DIR/ulix-host.log" "$RUN_DIR/ulix"
```

### Native Vulkan upload comparison

Build `vulkan-upload.c` as a Linux executable for each guest with `-std=c11 -O2` and
the corresponding Vulkan loader (`-Wl,-l:libvulkan.so.1`). Use the regular Debian
Ulix desktop on the Pad. For WineTong, use the same kernel, Gadget worker and
product rootfs as the baseline. Add the AMD64 binary and a script that invokes
it at the GPU smoke hook after `udevadm settle` in a copy of the guest `uml-init`.
Run with `setpriv` as `winetong`, as the original hook does. Write the report to
`$XDG_RUNTIME_DIR` and copy it to `/mnt/winetong-downloads` after completion.
Use `pack-rootfs.sh` and the isolated disk and prefix layout from
`winetong/tests/swapchain-diagnostic.patch` to build and sign the diagnostic HAP.
Compare its packaged kernel and worker hashes with the regular HAP. Inside
that guest set `VK_DRIVER_FILES` to
`/usr/local/libexec/winetong-venus.json`. In Ulix, copy the binary from Downloads
to an executable guest path and use the distribution's Virtio ICD.

```sh
vulkan-upload Venus > "$RUN_DIR/guest-vulkan-upload.tsv"
python3 -B scripts/graphics-acceptance/report-upload-damage.py vulkan "$RUN_DIR/guest-vulkan-upload.tsv"
```

The fixture verifies the adapter, reports the allocation masks and types, and
writes 1920×1080 RGBA8 to ordinary RAM and to a mapped buffer with DXVK's staging
usage and memory requirements. Both copies call the same guest `memcpy` with the
same input in alternating order. Vulkan queue submission and the fence wait
after it are timed separately. A separate transfer reads back the optimal-tiled
image and compares every byte for each iteration. The three timed rounds have
24 samples each, after three checked warm-up transfers per round.

`vulkan-upload-win.c` runs the same workload through Wine Vulkan, directly
from WineTong's Downloads view. Use a UCRT MinGW toolchain and build two PE32+
executables. The second one changes the CPU copy routine to `REP MOVSB`.

```sh
acceptance=scripts/graphics-acceptance
{
    printf 'LIBRARY vulkan-1.dll\nEXPORTS\n'
    rg -o '\bvk[A-Z][a-zA-Z0-9]+\(' "$acceptance/vulkan-upload.c" | tr -d '(' | sort -u
} > "$RUN_DIR/vulkan-1.def"
"$MINGW_BIN/llvm-dlltool" -m i386:x86-64 -d "$RUN_DIR/vulkan-1.def" -l "$RUN_DIR/libvulkan-1.a"
"$MINGW_BIN/x86_64-w64-mingw32-clang" -O2 -Wall -Wextra -Werror \
    -I "$VULKAN_HEADERS" "$acceptance/vulkan-upload-win.c" "$RUN_DIR/libvulkan-1.a" \
    -o "$RUN_DIR/00-vulkan-ucrt.exe"
"$MINGW_BIN/x86_64-w64-mingw32-clang" -O2 -Wall -Wextra -Werror -DREP_COPY \
    -I "$VULKAN_HEADERS" "$acceptance/vulkan-upload-win.c" "$RUN_DIR/libvulkan-1.a" \
    -o "$RUN_DIR/00-vulkan-rep.exe"
```

`VULKAN_HEADERS` contains the Khronos `vulkan` and `vk_video` include directories.
Run each executable to completion before starting the next. Apply the same
reporter to `vulkan-upload-ucrt.tsv` and `vulkan-upload-rep.tsv` in `Z:`.

For an interleaved comparison, build the Windows fixture with `-DPAIRED_COPY`
and launch the resulting PE32+ from `Z:`. One process rotates the UCRT, explicit
SSE2 and `REP MOVSB` copies through the same staging buffer and ordinary RAM.
The two page-local controls copy the first 4 KiB repeatedly, for the same total
byte count. They seed the rest of each buffer outside the timed copy and verify
the whole texture after every upload.

Build `vulkan-upload-arm64.c` with the ARM64 Linux compiler and
`-std=c11 -O2 -Wl,-l:libvulkan.so.1`. Run on Debian Ulix with the distribution's
Virtio ICD. The loops use four 128-bit loads and stores per 64 bytes. They
compare `DMB ISH` after each load, after each store, after both, and after the
four stores as a group, with an otherwise identical loop without barriers.

```sh
python3 -B scripts/graphics-acceptance/report-upload-damage.py vulkan --paired "$RUN_DIR/vulkan-upload-paired.tsv"
python3 -B scripts/graphics-acceptance/report-upload-damage.py vulkan --paired "$RUN_DIR/ulix-upload-block-control.tsv"
```

### Cached upload mapping experiment

Apply `venus-upload-shadow-probe.patch` to a copy of the OHOS renderer source
tree produced by `build-virgl-deps.sh --venus`. Build it with the same cross file
and Meson options as the original renderer and link it into a diagnostic
WineTong Gadget worker. Use the current WineTong disk and its matching kernel
contract for both cases.

Build three PE32+ fixtures using the UCRT commands above. Add
`-DCACHED_STAGING_COMPARISON` to each. Use no further flag for the direct
mapping, `-DCACHED_STAGING_PROBE=1` for the cached mapping with host `memcpy`,
and `-DCACHED_STAGING_PROBE=2` for the cached mapping with explicit ARM64
vector copies. Each uses stock UCRT and combines the texture transfer and
readback into a single submission. The padded allocation size identifies the
fixture's upload-only buffer to the diagnostic renderer. The benchmark
overwrites the entire tested range and waits for its fence before reusing the
mapping. The readback buffer uses the regular mapping. This diagnostic patch
must be used only with the benchmark. A production implementation would need
to track which ranges each submission uses and enforce rules for GPU writes,
aliases, and CPU access across queues.

Run the executables from the same WineTong session on the Pad. Retrieve their
reports from the shared Downloads folder.

```bash
for mode in direct cached vector; do
    python3 -B scripts/graphics-acceptance/report-upload-damage.py vulkan --end-to-end \
        "$RUN_DIR/vulkan-upload-$mode.tsv"
done
```

Compare `mapped_to_fence` across the cases. It includes the UCRT write,
queue submission, renderer copy and completed GPU readback. Verify all 81
byte-for-byte comparisons per execution. Check the renderer's
`upload_shadow_mapped` and `upload_shadow_copy_ns` records to confirm the
test used the cached mapping and separate host copy.

### Direct GPU reads from cached native memory

Build the native-only diagnostic HAP with the WineTong debug signing profile
for the test Pad. It uses the WineTong bundle to reuse the test profile and
runs Vulkan from an ability thread without starting a guest.

```bash
bash scripts/graphics-acceptance/build-native-cache-hap.sh "$NEW_STAGE" "$SIGNING_JSON"
```

Install `native-cache.hap` on the Pad. Launch a fresh process for each case,
passing `--ps mode MODE` to `aa start -a EntryAbility -b app.hackeris.winetong`.
Use `coherent`, `cached`, `import-vk`, `import-fd`, `export-vk` and `export-fd`.
Collect Hilog tag `UploadNative` for the process. Each passing run has 24
`cache-sample` rows and `cache-pass` with 27 successful readbacks after
including warm-up. Sample columns after the index are CPU write, cache
synchronization, submit through fence, and total nanoseconds.

The Vulkan mappings use `vkFlushMappedMemoryRanges` for non-coherent memory.
The FD alias cases use `DMA_BUF_IOCTL_SYNC` to bracket CPU writes and transfer
buffer ownership between the foreign and Vulkan queues. The GPU reads the
staging buffer directly and copies its contents into the texture. Compare
`import-fd` and `coherent` in alternating runs. Restore the regular HAP after
the experiment.

# UML Minimal HarmonyOS App

Minimal Stage-model HarmonyOS app whose only functional verification flow is
an Alpine 3.24.4 terminal. The app boots `uml-alpine.img.gz` directly with
`root=/dev/ubda1`, `rootfstype=ext4` and `init=/usr/local/sbin/uml-init`; the
guest prints `ULIX_GUEST_READY` on `hvc0` and accepts console input.

The former initramfs, Ubuntu/GPU, Android first-stage, host GPU, Vulkan,
platform POC and disk/display probe flows are removed.

## Layout

```text
AppScope/                 app identity and icons
entry/src/main/ets/       UIAbility and the minimal Index page
entry/src/main/cpp/       libentry.so: hello/add and the Alpine shell bridge
guest/alpine/             pinned minirootfs checksum and the guest init
scripts/                  disk, staging and device-check helpers
worker/                   app worker target
```

## Build

The worker uses the selected arm64 kernel contract and the prepared Kernarium
source:

```sh
ndk=/path/to/openharmony/native
cmake -S app/worker -B .build/alpine-worker \
  -DCMAKE_TOOLCHAIN_FILE="$ndk/build/cmake/ohos.toolchain.cmake" -DOHOS_ARCH=arm64-v8a \
  -DUML_KERNARIUM_SOURCE="$PWD/.build/source" \
  -DUML_OHOS_KERNEL_CONTRACT="$PWD/.build/kernel/vmlinux.contract" \
  -DUML_OHOS_SLIRP_PREFIX="$PWD/.build/slirp-prefix" -DCMAKE_BUILD_TYPE=Release
cmake --build .build/alpine-worker --target uml_shell_worker
```

Build the terminal disk from the pinned minirootfs:

```sh
mkdir -p .build/alpine
curl -fL -o .build/alpine/alpine-minirootfs-3.24.4-aarch64.tar.gz \
  https://dl-cdn.alpinelinux.org/alpine/v3.24/releases/aarch64/alpine-minirootfs-3.24.4-aarch64.tar.gz
bash app/scripts/build-alpine-disk.sh .build/alpine-disk \
  .build/alpine/alpine-minirootfs-3.24.4-aarch64.tar.gz
```

Stage the HAP sources and build the signed HAP:

```sh
bash app/scripts/stage-shell.sh .build/alpine-stage \
  .build/kernel/vmlinux .build/alpine-worker/libuml_shell_worker.so \
  .build/alpine-disk/uml-alpine.img.gz
node tools/build-signed.js "$PWD/.build/alpine-stage/app" app/.local/agc-signing.json
```

The signing config expects its certificate material under the project's
`.certs/`; copy the local `app/.certs/` into the staged project when building
from a staging directory.

## Device check

Install the signed HAP, then run:

```sh
bash app/scripts/check-shell-device.sh <hdc-device> .build/alpine-check
```

The check waits for `ULIX_GUEST_READY`, runs `uname -m` and expects
`aarch64`, then sends `exit 0` and waits for the worker result with
`errno=0`.

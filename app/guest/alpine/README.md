# Alpine terminal media

The UML Minimal terminal disk uses Alpine 3.24.4 aarch64:

- Source: `https://dl-cdn.alpinelinux.org/alpine/v3.24/releases/aarch64/alpine-minirootfs-3.24.4-aarch64.tar.gz`
- SHA-256: pinned in `alpine-arm64.sha256`.
- `alpine-init` comes from the Ulix product tree (`f02a465`, `ulix/guest/alpine-init`), GPL-2.0-or-later. It starts the BusyBox shell on `hvc0`, prints `ULIX_GUEST_READY`, and powers off when the shell exits.
- `app/scripts/build-alpine-disk.sh` builds the 256 MiB GPT/ext4 disk and installs the init as `/usr/local/sbin/uml-init`.

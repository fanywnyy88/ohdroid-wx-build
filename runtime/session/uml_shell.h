/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef UML_OHOS_SHELL_H
#define UML_OHOS_SHELL_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define UML_OHOS_SHELL_ABI_VERSION 19
#define UML_OHOS_MAX_GUEST_ARGS 48U
#define UML_OHOS_MAX_GUEST_ARG_BYTES 512U
#define UML_OHOS_MAX_CPUS 16U
#define UML_OHOS_SHARE_SLOTS 2
#define UML_OHOS_MAX_HOST_FORWARDS 16U
#define UML_OHOS_MAX_HOST_FORWARD_BYTES 128U

struct uml_ohos_shell_diagnostics {
    int verify_image;
    int inject_disk_write_error;
    int virtio_console;
    const char *scratch_disk_path;
};

/* Identity of the verified image attached to this session. An empty ID
 * leaves ahead-of-time execution disabled. */
struct uml_ohos_aot_release {
    char id[96];
    uint8_t manifest_sha256[32];
    uint8_t system_sha256[32];
};

struct uml_ohos_shell_args {
    uint32_t abi_version;
    int kernel_fd;
    int console_fd;
    /* Initramfs backing borrowed from the caller. The worker copies
     * initramfs_length bytes starting at initramfs_offset and passes the copy
     * as initrd=. initramfs_fd = -1 with a zero offset and length selects a
     * direct root boot: no initrd= is passed, and the kernel mounts the root=
     * device and runs the init= supplied through guest_args. A provided
     * initramfs must be a non-empty range of a regular file. */
    int initramfs_fd;
    uint64_t initramfs_offset;
    uint64_t initramfs_length;
    const char *cache_dir;
    const char *disk_path;
    int hvc_console;
    const char *management_dir;
    int enable_network;
    int enable_vsock;
    /* Attach the Virtio Sound device when the worker has the audio backend.
     * Zero leaves the guest without a sound card: Wine starts no audio driver
     * and the host opens no audio stream. Read once at session start. */
    int enable_audio;
    int scanout_fd;
    int scanout_notify_fd;
    /* Boot scanout extent in pixels: the session fixes the desktop size at
     * start. Zero keeps the frame channel default. */
    uint32_t scanout_width;
    uint32_t scanout_height;
    /* vCPUs to bring up for this session, 1..UML_OHOS_MAX_CPUS. Zero uses
     * the worker's build-time default (UML_OHOS_SMP_CPUS, or 1 without SMP).
     * The kernel clamps the value to its CONFIG_NR_CPUS. */
    uint32_t cpu_count;
    int keyboard_fd;
    int mouse_fd;
    /* Absolute pointer. Advertised axes span the boot scanout extent, so the
     * app can place the guest cursor at a touch point instead of stepping it
     * there with relative reports. -1 keeps the device absent. */
    int touch_fd;
    const char *readonly_disk_path;
    const struct uml_ohos_shell_diagnostics *diagnostics;
    int share_fds[UML_OHOS_SHARE_SLOTS];
    int control_fd;
    uint32_t control_port;
    uint32_t control_timeout_ms;
    uint64_t guest_memory_bytes;
    uint32_t guest_arg_count;
    const char *const *guest_args;
    /* Host listeners forwarded into the guest, in
     * "[tcp:|udp:][HOSTADDR:]HOSTPORT-[GUESTADDR:]GUESTPORT" form. An omitted
     * address is written as the port alone. The SLiRP defaults apply to omitted
     * addresses: 127.0.0.1 on the host and the DHCP lease (10.0.2.15) in the
     * guest. */
    uint32_t host_forward_count;
    char host_forwards[UML_OHOS_MAX_HOST_FORWARDS][UML_OHOS_MAX_HOST_FORWARD_BYTES];
    struct uml_ohos_aot_release aot_release;
};

struct uml_ohos_shell_result {
    unsigned int resolved_imports;
    int entry_result;
    int shutdown_kind;
};

/* Runs one kernel on a dedicated native thread. Input descriptors are borrowed.
 * Returns a positive host errno on setup
 * failure. A run reports the kernel entry result and shutdown kind separately.
 */
int uml_ohos_shell_run(const struct uml_ohos_shell_args *args, struct uml_ohos_shell_result *result);

/* Opens a host-initiated stream to the current guest. Returns an owned socket
 * descriptor or a negated errno. The guest cannot start host connections.
 */
int uml_ohos_shell_connect_vsock(uint32_t guest_port, uint32_t timeout_ms);

#ifdef __cplusplus
}
#endif
#endif

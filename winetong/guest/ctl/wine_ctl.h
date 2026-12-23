/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef UML_OHOS_WINE_CTL_H
#define UML_OHOS_WINE_CTL_H

/* Single authority for the WineTong guest control protocol. The guest service
 * (winetong/guest/ctl) and the OHOS worker both include this header. Wire
 * layout is little-endian field by field; never memcpy the structs.
 *
 * Wire layout changes bump WINETONG_CTL_ABI_VERSION: the guest service
 * rejects frames that carry another version, so both ends and the HAP mirror
 * of these constants must move in the same commit. History: v1 fixed the
 * 24-byte frame, port 5201, Hello/GetState/Launch/TaskQuery; v2 added the
 * Launch reply payload. v3 adds Launch options and Wine process operations.
 */

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define WINETONG_CTL_ABI_VERSION 3
/* String form of the wire ABI, embedded in a compiled service so media
 * staging can reject a stale binary without executing it. */
#define WINETONG_CTL_STRINGIFY_INNER(value) #value
#define WINETONG_CTL_STRINGIFY(value) WINETONG_CTL_STRINGIFY_INNER(value)
#define WINETONG_CTL_ABI_MARKER \
    "winetong_ctl wire-abi=" WINETONG_CTL_STRINGIFY(WINETONG_CTL_ABI_VERSION)
#define WINETONG_CTL_VSOCK_PORT 5201
#define WINETONG_CTL_MAGIC 0x31544357 /* 'WCT1' little-endian */

/* Fixed frame sizes in bytes; each struct is padding-free at these sizes. */
#define WINETONG_CTL_HEADER_SIZE 24
#define WINETONG_CTL_HELLO_SIZE 4
#define WINETONG_CTL_STATE_SIZE 8
#define WINETONG_CTL_TASK_SIZE 8
#define WINETONG_CTL_LAUNCH_REPLY_SIZE 8
/* Fixed prefix of a Launch payload. The struct below lists all five fields;
 * the remainder of the payload is path, argv and workdir bytes. */
#define WINETONG_CTL_LAUNCH_FIXED_SIZE 16
/* Payload cap shared by every opcode, enforced by the guest service. */
#define WINETONG_CTL_MAX_PAYLOAD 4096

/* Header opcodes. */
#define WINETONG_CTL_HELLO 1
#define WINETONG_CTL_GET_STATE 2
#define WINETONG_CTL_LAUNCH 3
#define WINETONG_CTL_TASK_QUERY 4
#define WINETONG_CTL_PROCESS_LIST 5
#define WINETONG_CTL_PROCESS_END 6

/* Reply status. */
#define WINETONG_CTL_STATUS_OK 0
#define WINETONG_CTL_STATUS_UNSUPPORTED 1
#define WINETONG_CTL_STATUS_EINVAL 2
#define WINETONG_CTL_STATUS_BUSY 3
#define WINETONG_CTL_STATUS_NOT_FOUND 4

/* Launch drive selector in winetong_ctl_launch.drive. */
#define WINETONG_CTL_DRIVE_C 0
#define WINETONG_CTL_DRIVE_Z 1

/* Launch options: low bits select a Direct3D renderer or open a directory,
 * high byte selects the per-executable Wine version. Version 0 leaves the
 * prefix untouched. Version 1 removes the executable's override. */
#define WINETONG_CTL_RENDERER_MASK 3u
#define WINETONG_CTL_RENDERER_OPENGL 1u
#define WINETONG_CTL_RENDERER_VULKAN 2u
#define WINETONG_CTL_RENDERER_DXVK 3u
#define WINETONG_CTL_OPEN_DIRECTORY 4u
#define WINETONG_CTL_WINDOWS_SHIFT 8
#define WINETONG_CTL_WINDOWS_MAX 6u

/* PROCESS_LIST takes a u32 PID cursor. The reply starts with the next
 * cursor (0 at end), followed by records with this prefix: u32 Windows
 * PID, u32 FILETIME low, u32 FILETIME high, u16 flags, u16 UTF-8 name size.
 * PROCESS_END takes the first three fields of a record as its identity. */
#define WINETONG_CTL_PROCESS_CURSOR_SIZE 4u
#define WINETONG_CTL_PROCESS_ID_SIZE 12u
#define WINETONG_CTL_PROCESS_FIXED_SIZE 16u
#define WINETONG_CTL_PROCESS_PROTECTED 1u
#define WINETONG_CTL_PROCESS_NAME_MAX 224u

/* winetong_ctl_task states. */
#define WINETONG_CTL_TASK_ACCEPTED 1
#define WINETONG_CTL_TASK_RUNNING 2
#define WINETONG_CTL_TASK_EXITED 3
#define WINETONG_CTL_TASK_UNKNOWN 4

/* winetong_ctl_state flags. */
#define WINETONG_CTL_FLAG_WESTON_READY (1u << 0)
#define WINETONG_CTL_FLAG_HOSTFS_C (1u << 1)
#define WINETONG_CTL_FLAG_HOSTFS_Z (1u << 2)
#define WINETONG_CTL_FLAG_WINE_SESSION_UP (1u << 3)

struct winetong_ctl_header {
    uint32_t magic;
    uint16_t version;
    uint16_t opcode;
    uint32_t request_id;
    uint32_t status;
    uint32_t payload_length;
    uint32_t reserved;
};

struct winetong_ctl_hello {
    uint16_t proto_version;
    uint16_t service_version;
};

struct winetong_ctl_state {
    uint32_t flags;
    uint32_t wine_pid;
};

/* Launch payload: the WINETONG_CTL_LAUNCH_FIXED_SIZE prefix in little-endian,
 * then the relative path bytes (no drive letter, no NUL byte), then argc
 * NUL-terminated argument strings, then the workdir bytes. Drive C resolves
 * to $WINEPREFIX/drive_c (or $HOME/.wine/drive_c), drive Z to the guest
 * download mount /mnt/winetong-downloads. The whole payload stays within
 * WINETONG_CTL_MAX_PAYLOAD. */
struct winetong_ctl_launch {
    uint16_t drive;
    uint16_t options;
    uint32_t path_length;
    uint32_t argc;
    uint32_t workdir_length;
};

/* TaskQuery reply payload; the request_id travels in the header field. An
 * unknown request_id reports WINETONG_CTL_TASK_UNKNOWN with status OK. */
struct winetong_ctl_task {
    uint8_t state;
    uint8_t reserved[3];
    int32_t exit_code;
};

/* Launch reply payload, carried only on an OK reply; every error reply keeps
 * an empty payload. The guest forks the target as an independent "wine
 * <target>" child, so pid is the real guest process. A duplicate request_id
 * is an idempotent accept: it replies the pid recorded for the first accept
 * while that instance is still running, and 0 once it has been reaped. */
struct winetong_ctl_launch_reply {
    int32_t pid;
    uint8_t reserved[4];
};

static inline void winetong_ctl_put_le16(uint8_t *out, uint16_t value)
{
    out[0] = (uint8_t)(value & 0xffu);
    out[1] = (uint8_t)((value >> 8) & 0xffu);
}

static inline void winetong_ctl_put_le32(uint8_t *out, uint32_t value)
{
    out[0] = (uint8_t)(value & 0xffu);
    out[1] = (uint8_t)((value >> 8) & 0xffu);
    out[2] = (uint8_t)((value >> 16) & 0xffu);
    out[3] = (uint8_t)((value >> 24) & 0xffu);
}

static inline uint16_t winetong_ctl_get_le16(const uint8_t *in)
{
    return (uint16_t)((uint16_t)in[0] | ((uint16_t)in[1] << 8));
}

static inline uint32_t winetong_ctl_get_le32(const uint8_t *in)
{
    return (uint32_t)in[0] | ((uint32_t)in[1] << 8) |
           ((uint32_t)in[2] << 16) | ((uint32_t)in[3] << 24);
}

/* Writes the 24-byte little-endian frame for header. The reserved field goes
 * out as zero regardless of its value. Returns WINETONG_CTL_HEADER_SIZE, or 0
 * on a null argument.
 */
static inline size_t winetong_ctl_encode_header(uint8_t out[WINETONG_CTL_HEADER_SIZE],
                                                const struct winetong_ctl_header *header)
{
    if (out == NULL || header == NULL)
        return 0;
    winetong_ctl_put_le32(out + 0, header->magic);
    winetong_ctl_put_le16(out + 4, header->version);
    winetong_ctl_put_le16(out + 6, header->opcode);
    winetong_ctl_put_le32(out + 8, header->request_id);
    winetong_ctl_put_le32(out + 12, header->status);
    winetong_ctl_put_le32(out + 16, header->payload_length);
    winetong_ctl_put_le32(out + 20, 0);
    return WINETONG_CTL_HEADER_SIZE;
}

/* Parses a frame produced by winetong_ctl_encode_header into header, which is
 * left untouched on failure. Returns 0 on success, -1 on a null argument, -2
 * on a magic or version mismatch. Callers bound payload_length against their
 * own buffer size before reading a payload. A non-zero reserved field is
 * tolerated; encode always writes zero there.
 */
static inline int winetong_ctl_decode_header(struct winetong_ctl_header *header,
                                             const uint8_t in[WINETONG_CTL_HEADER_SIZE])
{
    if (header == NULL || in == NULL)
        return -1;
    if (winetong_ctl_get_le32(in + 0) != WINETONG_CTL_MAGIC)
        return -2;
    if (winetong_ctl_get_le16(in + 4) != (uint16_t)WINETONG_CTL_ABI_VERSION)
        return -2;
    header->magic = winetong_ctl_get_le32(in + 0);
    header->version = winetong_ctl_get_le16(in + 4);
    header->opcode = winetong_ctl_get_le16(in + 6);
    header->request_id = winetong_ctl_get_le32(in + 8);
    header->status = winetong_ctl_get_le32(in + 12);
    header->payload_length = winetong_ctl_get_le32(in + 16);
    header->reserved = winetong_ctl_get_le32(in + 20);
    return 0;
}

#ifdef __cplusplus
}
#endif
#endif

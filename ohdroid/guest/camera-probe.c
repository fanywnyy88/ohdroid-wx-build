// SPDX-License-Identifier: GPL-2.0-or-later
//
// Guest-side V4L2 probe for the Virtio camera nodes. It prints the driver,
// the formats and the current format, then captures one frame through the
// MMAP streaming API, so a guest without a camera provider can still prove
// that the device and the host's frames reach it.
//
// Build and run with ohdroid/scripts/build-guest-probe.sh; the binary is
// static and runs on the guest's Android kernel. The nodes belong to the
// camera group, so run it as a process in that group (the adb shell is not).

#include <errno.h>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

static int xioctl(int fd, unsigned long request, void *argument)
{
    int result;
    do {
        result = ioctl(fd, request, argument);
    } while (result < 0 && errno == EINTR);
    return result;
}

static const char *fourccName(uint32_t format, char text[5])
{
    text[0] = (char)(format & 0xff);
    text[1] = (char)((format >> 8) & 0xff);
    text[2] = (char)((format >> 16) & 0xff);
    text[3] = (char)((format >> 24) & 0xff);
    text[4] = '\0';
    for (int index = 0; index < 4; ++index)
        if (text[index] < 0x20 || text[index] > 0x7e)
            text[index] = '.';
    return text;
}

static void printPlane(const char *prefix, unsigned int index, const void *data, size_t size)
{
    const unsigned char *bytes = data;
    printf("%s plane %u: %zu bytes, first bytes", prefix, index, size);
    for (size_t offset = 0; offset < size && offset < 8; ++offset)
        printf(" %02x", bytes[offset]);
    printf("\n");
}

int main(int argc, char **argv)
{
    const char *path = argc > 1 ? argv[1] : "/dev/video10";
    int fd = open(path, O_RDWR | O_NONBLOCK);
    if (fd < 0) {
        fprintf(stderr, "%s: open failed: %s\n", path, strerror(errno));
        return 1;
    }

    struct v4l2_capability capability;
    memset(&capability, 0, sizeof(capability));
    if (xioctl(fd, VIDIOC_QUERYCAP, &capability) < 0) {
        fprintf(stderr, "%s: VIDIOC_QUERYCAP failed: %s\n", path, strerror(errno));
        close(fd);
        return 1;
    }
    printf("driver=%s card=%s bus=%s caps=0x%08x device_caps=0x%08x\n",
        (const char *)capability.driver, (const char *)capability.card, (const char *)capability.bus_info,
        capability.capabilities, capability.device_caps);

    for (unsigned int index = 0;; ++index) {
        struct v4l2_fmtdesc description;
        memset(&description, 0, sizeof(description));
        description.index = index;
        description.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        if (xioctl(fd, VIDIOC_ENUM_FMT, &description) < 0)
            break;
        char text[5];
        printf("format %u: %s (%s) flags=0x%08x\n", index, fourccName(description.pixelformat, text),
            description.description, description.flags);
    }

    struct v4l2_format format;
    memset(&format, 0, sizeof(format));
    format.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (xioctl(fd, VIDIOC_G_FMT, &format) < 0) {
        fprintf(stderr, "%s: VIDIOC_G_FMT failed: %s\n", path, strerror(errno));
        close(fd);
        return 1;
    }
    {
        char text[5];
        printf("current: %s %ux%u bytes_per_line=%u sizeimage=%u\n",
            fourccName(format.fmt.pix.pixelformat, text), format.fmt.pix.width,
            format.fmt.pix.height, format.fmt.pix.bytesperline, format.fmt.pix.sizeimage);
    }

    struct v4l2_requestbuffers request;
    memset(&request, 0, sizeof(request));
    request.count = 4;
    request.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    request.memory = V4L2_MEMORY_MMAP;
    if (xioctl(fd, VIDIOC_REQBUFS, &request) < 0) {
        fprintf(stderr, "%s: VIDIOC_REQBUFS failed: %s\n", path, strerror(errno));
        close(fd);
        return 1;
    }
    printf("buffers: %u\n", request.count);

    struct Mapping {
        void *address;
        size_t length;
    } mappings[4];
    if (request.count > 4)
        request.count = 4;
    for (unsigned int index = 0; index < request.count; ++index) {
        struct v4l2_buffer buffer;
        memset(&buffer, 0, sizeof(buffer));
        buffer.index = index;
        buffer.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        buffer.memory = V4L2_MEMORY_MMAP;
        if (xioctl(fd, VIDIOC_QUERYBUF, &buffer) < 0) {
            fprintf(stderr, "%s: VIDIOC_QUERYBUF %u failed: %s\n", path, index, strerror(errno));
            close(fd);
            return 1;
        }
        mappings[index].length = buffer.length;
        mappings[index].address = mmap(NULL, buffer.length, PROT_READ | PROT_WRITE, MAP_SHARED, fd,
            (off_t)buffer.m.offset);
        if (mappings[index].address == MAP_FAILED) {
            fprintf(stderr, "%s: mmap %u failed: %s\n", path, index, strerror(errno));
            close(fd);
            return 1;
        }
        if (xioctl(fd, VIDIOC_QBUF, &buffer) < 0) {
            fprintf(stderr, "%s: VIDIOC_QBUF %u failed: %s\n", path, index, strerror(errno));
            close(fd);
            return 1;
        }
    }

    enum v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (xioctl(fd, VIDIOC_STREAMON, &type) < 0) {
        fprintf(stderr, "%s: VIDIOC_STREAMON failed: %s\n", path, strerror(errno));
        close(fd);
        return 1;
    }

    struct pollfd entry = {fd, POLLIN, 0};
    const int ready = poll(&entry, 1, 5000);
    if (ready <= 0) {
        fprintf(stderr, "%s: no frame within 5 s: %s\n", path, ready < 0 ? strerror(errno) : "timeout");
        xioctl(fd, VIDIOC_STREAMOFF, &type);
        close(fd);
        return 1;
    }

    struct v4l2_buffer buffer;
    memset(&buffer, 0, sizeof(buffer));
    buffer.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    buffer.memory = V4L2_MEMORY_MMAP;
    if (xioctl(fd, VIDIOC_DQBUF, &buffer) < 0) {
        fprintf(stderr, "%s: VIDIOC_DQBUF failed: %s\n", path, strerror(errno));
        xioctl(fd, VIDIOC_STREAMOFF, &type);
        close(fd);
        return 1;
    }
    printf("frame: index=%u sequence=%u bytesused=%u flags=0x%08x field=%u\n",
        buffer.index, buffer.sequence, buffer.bytesused, buffer.flags, buffer.field);
    if (buffer.index < request.count)
        printPlane("frame", 0, mappings[buffer.index].address,
            buffer.bytesused ? buffer.bytesused : mappings[buffer.index].length);

    xioctl(fd, VIDIOC_STREAMOFF, &type);
    for (unsigned int index = 0; index < request.count; ++index)
        munmap(mappings[index].address, mappings[index].length);
    close(fd);
    return 0;
}

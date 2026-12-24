// SPDX-License-Identifier: GPL-2.0-or-later
// The host's cameras through the OHOS Camera Kit NDK. Discovery reads the
// camera list and its output capabilities without asking for permission; a
// capture session opens the camera and delivers NV21 preview frames through a
// native ImageReceiver, which this source turns into the NV12 frames the
// Virtio camera device publishes. A still asks the camera's photo output for a
// JPEG and hands it to the device unchanged.
//
// A picture is the camera's frame as the platform defines it, preview and
// still alike, and the guest turns both by the camera's angle. A foldable
// host turns its capture to keep that angle the same in every fold state, so
// the angle told to the guest when the camera is found holds for the camera's
// life and the host's fold state stays invisible to the guest.
//
// The cameras it describes are the ones the guest is told about: the back and
// front camera, preview formats up to 1080p and JPEG stills within the small
// tier's limits (12 MP for the back camera, 3 MP for the front). The image's
// layout bf-small (runtime/session/worker_camera.h) states the same set.

#include "ohos_camera.hpp"

#include <hilog/log.h>
#include <multimedia/image_framework/image/image_native.h>
#include <multimedia/image_framework/image/image_receiver_native.h>
#include <native_buffer/buffer_common.h>
#include <native_buffer/native_buffer.h>
#include <ohcamera/camera.h>
#include <ohcamera/camera_device.h>
#include <ohcamera/camera_input.h>
#include <ohcamera/camera_manager.h>
#include <ohcamera/capture_session.h>
#include <ohcamera/photo_output.h>
#include <ohcamera/preview_output.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace uml::platform {
namespace {

constexpr char Tag[] = "UMLCamera";

// Diagnosis only: with OHDROID_CAMERA_DUMP set, the first preview buffer as
// the camera delivers it and every still are written to the app's cache
// directory, where hdc can read them.
std::string gDumpDirectory;
std::atomic<bool> gPreviewDumped {false};
std::atomic<bool> gConvertedDumped {false};
std::atomic<uint32_t> gStillDumped {0};

bool dumpWanted() { return !gDumpDirectory.empty() && std::getenv("OHDROID_CAMERA_DUMP") != nullptr; }

void dumpFile(const std::string& name, const void* data, std::size_t size)
{
    const std::string path = gDumpDirectory + "/" + name;
    std::ofstream out(path, std::ios::binary);
    if (!out) {
        OH_LOG_Print(LOG_APP, LOG_ERROR, 0, Tag, "dump_failed path=%{public}s", path.c_str());
        return;
    }
    out.write(static_cast<const char*>(data), static_cast<std::streamsize>(size));
    OH_LOG_Print(LOG_APP, LOG_INFO, 0, Tag, "dump=%{public}s bytes=%{public}zu", path.c_str(), size);
}

// OHOS's YUV 420 semi-planar preview format is NV21 (Y plus interleaved V, U),
// and its JPEG photo format is a complete JFIF file.
constexpr Camera_Format FormatYuv420Sp = CAMERA_FORMAT_YUV_420_SP;
constexpr Camera_Format FormatJpeg = CAMERA_FORMAT_JPEG;
// The component types an OH_ImageNative carries (image_common.h's own
// numbering, shared with the ArkTS image.ComponentType enum).
constexpr uint32_t ComponentY = 1;
constexpr uint32_t ComponentU = 2;
constexpr uint32_t ComponentV = 3;
constexpr uint32_t ComponentJpeg = 4;
constexpr uint32_t ComponentUv = 5;

// The camera's preview image is one native buffer; the image framework names
// its single component by the buffer's pixel format, an OH_NativeBuffer_Format
// value: 24 is YCBCR_420_SP (NV12), 25 YCRCB_420_SP (NV21).
constexpr uint32_t NativeFormatNv12 = NATIVEBUFFER_PIXEL_FMT_YCBCR_420_SP;
constexpr uint32_t NativeFormatNv21 = NATIVEBUFFER_PIXEL_FMT_YCRCB_420_SP;

std::atomic<unsigned> gShapeLogs{0};

// The small tier: 1080p video on the back camera, a 12 MP still there and a
// 3 MP one on the front camera (darwin/device/camera/camera_tiers.hpp).
constexpr uint64_t BackStillPixels = 12'000'000;
constexpr uint64_t FrontStillPixels = 3'000'000;
constexpr uint32_t PreviewPixels = 1920u * 1080u;

uint64_t MonotonicNow() {
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(now).count());
}

struct Plane {
    OH_NativeBuffer* buffer = nullptr;
    void* data = nullptr;
    size_t size = 0;
    int32_t rowStride = 0;
    int32_t pixelStride = 0;
};

bool ReadPlane(OH_ImageNative* image, uint32_t type, Plane& plane) {
    if (OH_ImageNative_GetByteBuffer(image, type, &plane.buffer) != IMAGE_SUCCESS || plane.buffer == nullptr)
        return false;
    if (OH_ImageNative_GetBufferSize(image, type, &plane.size) != IMAGE_SUCCESS)
        return false;
    if (OH_ImageNative_GetRowStride(image, type, &plane.rowStride) != IMAGE_SUCCESS)
        return false;
    if (OH_ImageNative_GetPixelStride(image, type, &plane.pixelStride) != IMAGE_SUCCESS)
        return false;
    if (OH_NativeBuffer_Map(plane.buffer, &plane.data) != 0 || plane.data == nullptr)
        return false;
    return true;
}

void ReleasePlane(Plane& plane) {
    if (plane.data != nullptr) {
        OH_NativeBuffer_Unmap(plane.buffer);
        plane.data = nullptr;
    }
}

bool ReadComponents(OH_ImageNative* image, std::vector<uint32_t>& types) {
    size_t count = 0;
    if (OH_ImageNative_GetComponentTypes(image, nullptr, &count) != IMAGE_SUCCESS || count == 0)
        return false;
    types.assign(count, 0);
    uint32_t* pointer = types.data();
    if (OH_ImageNative_GetComponentTypes(image, &pointer, &count) != IMAGE_SUCCESS)
        return false;
    types.resize(count);
    return true;
}

// What a JPEG states of itself: the frame size of its first start-of-frame
// segment and the orientation of its Exif segment. The device reads the same
// frame size and fails a still that is not the size the guest asked for, so
// the two are logged together.
namespace {

struct JpegFrame {
    uint32_t width = 0;
    uint32_t height = 0;
    uint16_t orientation = 0;
};

uint16_t ExifOrientation(const uint8_t* tiff, size_t size) {
    if (size < 8)
        return 0;
    const bool little = tiff[0] == 'I' && tiff[1] == 'I';
    const bool big = tiff[0] == 'M' && tiff[1] == 'M';
    if (!little && !big)
        return 0;
    const auto u16 = [&](size_t at) {
        return static_cast<uint16_t>(little ? tiff[at] | tiff[at + 1] << 8 : tiff[at] << 8 | tiff[at + 1]);
    };
    const auto u32 = [&](size_t at) {
        uint32_t value = 0;
        for (size_t index = 0; index < 4; ++index)
            value |= uint32_t(tiff[at + index]) << (little ? 8 * index : 8 * (3 - index));
        return value;
    };
    const size_t ifd = u32(4);
    if (ifd + 2 > size)
        return 0;
    const size_t count = u16(ifd);
    for (size_t index = 0; index < count; ++index) {
        const size_t entry = ifd + 2 + 12 * index;
        if (entry + 12 > size)
            return 0;
        if (u16(entry) == 0x0112)
            return u16(entry + 8);
    }
    return 0;
}

JpegFrame ReadJpegFrame(const uint8_t* data, size_t size) {
    JpegFrame frame;
    if (size < 4 || data[0] != 0xFF || data[1] != 0xD8)
        return frame;
    size_t at = 2;
    while (at + 4 <= size) {
        if (data[at] != 0xFF)
            break;
        const uint8_t marker = data[at + 1];
        if (marker == 0xFF) {
            ++at;
            continue;
        }
        if (marker == 0x01 || marker == 0xD8 || (marker >= 0xD0 && marker <= 0xD7)) {
            at += 2;
            continue;
        }
        const size_t length = size_t(data[at + 2]) << 8 | data[at + 3];
        if (length < 2 || at + 2 + length > size)
            break;
        const uint8_t* segment = data + at + 4;
        const size_t payload = length - 2;
        const bool startOfFrame = marker >= 0xC0 && marker <= 0xCF && marker != 0xC4 && marker != 0xC8 && marker != 0xCC;
        if (startOfFrame) {
            if (payload >= 5) {
                frame.height = uint32_t(segment[1]) << 8 | segment[2];
                frame.width = uint32_t(segment[3]) << 8 | segment[4];
            }
            break;
        }
        if (marker == 0xE1 && payload > 8 && std::memcmp(segment, "Exif\0\0", 6) == 0)
            frame.orientation = ExifOrientation(segment + 6, payload - 6);
        if (marker == 0xDA)
            break;
        at += 2 + length;
    }
    return frame;
}

} // namespace

// Copies one OH_ImageNative picture into a tightly packed NV12 buffer. The
// luma plane is copied row by row; the chroma plane's interleaved V, U pairs
// are swapped into U, V (the camera's NV21 to the device's NV12), or separate
// U and V planes are interleaved. Returns nothing for a picture of another
// shape.
std::shared_ptr<std::vector<uint8_t>> CopyFrame(OH_ImageNative* image, uint32_t& width, uint32_t& height,
    std::string& shape) {
    Image_Size size {};
    if (OH_ImageNative_GetImageSize(image, &size) != IMAGE_SUCCESS || size.width == 0 || size.height == 0)
        return nullptr;
    std::vector<uint32_t> types;
    if (!ReadComponents(image, types))
        return nullptr;
    if (gShapeLogs.fetch_add(1) < 4) {
        std::string text;
        for (const uint32_t type : types)
            text += std::to_string(type) + " ";
        OH_LOG_Print(LOG_APP, LOG_INFO, 0, Tag, "components=\"%{public}s\"", text.c_str());
    }
    // One buffer holding the whole picture: luma rows first, then the
    // interleaved chroma rows, both at the buffer's row stride. A single
    // component of the pixel format is how the camera's preview arrives.
    if (types.size() == 1 && (types[0] == NativeFormatNv12 || types[0] == NativeFormatNv21)) {
        width = size.width;
        height = size.height;
        if (width % 2 != 0 || height % 2 != 0)
            return nullptr;
        Plane plane {};
        if (!ReadPlane(image, types[0], plane))
            return nullptr;
        OH_NativeBuffer_Config config {};
        OH_NativeBuffer_GetConfig(plane.buffer, &config);
        const std::size_t rowStride = config.stride > 0 ? static_cast<std::size_t>(config.stride) :
            (plane.rowStride > 0 ? static_cast<std::size_t>(plane.rowStride) : width);
        const std::size_t chromaRows = height / 2;
        if (rowStride < width) {
            ReleasePlane(plane);
            return nullptr;
        }
        // The luma plane is allocated at the buffer's height, which can be
        // aligned above the picture's; the chroma plane follows it.
        const std::size_t lumaAllocation = config.height >= static_cast<int32_t>(height) ?
            static_cast<std::size_t>(config.height) : height;
        std::size_t chromaStride = rowStride;
        std::size_t chromaOffset = rowStride * lumaAllocation;
        if (plane.size < chromaOffset + chromaStride * chromaRows) {
            chromaOffset = rowStride * height;
            if (plane.size < chromaOffset + chromaStride * chromaRows)
                chromaStride = width;
            if (plane.size < chromaOffset + chromaStride * chromaRows) {
                ReleasePlane(plane);
                return nullptr;
            }
        }
        if (gShapeLogs.fetch_add(1) < 4) {
            OH_LOG_Print(LOG_APP, LOG_INFO, 0, Tag,
                "buffer width=%{public}d height=%{public}d stride=%{public}d format=%{public}d size=%{public}u "
                "chromaOffset=%{public}u chromaStride=%{public}u",
                config.width, config.height, config.stride, config.format,
                static_cast<uint32_t>(plane.size), static_cast<uint32_t>(chromaOffset),
                static_cast<uint32_t>(chromaStride));
        }
        if (dumpWanted() && !gPreviewDumped.exchange(true)) {
            const std::string name = "ohos-preview-" + std::to_string(width) + "x" + std::to_string(height) +
                "-stride" + std::to_string(config.stride) + "-format" + std::to_string(config.format) + ".bin";
            dumpFile(name, plane.data, plane.size);
        }
        const std::size_t lumaBytes = static_cast<std::size_t>(width) * height;
        const std::size_t chromaBytes = static_cast<std::size_t>(width) * height / 2;
        auto owner = std::make_shared<std::vector<uint8_t>>(lumaBytes + chromaBytes);
        const uint8_t* base = static_cast<const uint8_t*>(plane.data);
        for (uint32_t row = 0; row < height; ++row) {
            std::memcpy(owner->data() + static_cast<std::size_t>(row) * width,
                base + static_cast<std::size_t>(row) * rowStride, width);
        }
        uint8_t* chroma = owner->data() + lumaBytes;
        // The camera's YUV 420 picture is NV21: interleaved V, U pairs
        // (component 25, YCRCB_420_SP; checked against a still of the same
        // scene, which arrives through the camera's own JPEG encoder). The
        // device's NV12 wants U, V, so each pair is swapped.
        const bool nv21 = types[0] == NativeFormatNv21;
        for (uint32_t row = 0; row < height / 2; ++row) {
            const uint8_t* source = base + chromaOffset +
                static_cast<std::size_t>(row) * chromaStride;
            uint8_t* target = chroma + static_cast<std::size_t>(row) * width;
            if (nv21) {
                for (uint32_t pair = 0; pair < width / 2; ++pair) {
                    target[pair * 2] = source[pair * 2 + 1];
                    target[pair * 2 + 1] = source[pair * 2];
                }
            } else {
                std::memcpy(target, source, width);
            }
        }
        ReleasePlane(plane);
        shape = nv21 ? "nv21-whole" : "nv12-whole";
        if (dumpWanted() && !gConvertedDumped.exchange(true))
            dumpFile("ohos-preview-nv12.bin", owner->data(), owner->size());
        return owner;
    }

    uint32_t yType = 0, uvType = 0, uType = 0, vType = 0;
    for (const uint32_t type : types) {
        if (type == ComponentY) yType = type;
        else if (type == ComponentUv) uvType = type;
        else if (type == ComponentU) uType = type;
        else if (type == ComponentV) vType = type;
    }
    if (yType == 0 || (uvType == 0 && (uType == 0 || vType == 0)))
        return nullptr;
    width = size.width;
    height = size.height;
    if (width % 2 != 0 || height % 2 != 0)
        return nullptr;
    const size_t lumaBytes = static_cast<size_t>(width) * height;
    const size_t chromaBytes = static_cast<size_t>(width) * height / 2;
    auto owner = std::make_shared<std::vector<uint8_t>>(lumaBytes + chromaBytes);
    Plane y {};
    if (!ReadPlane(image, yType, y))
        return nullptr;
    if (y.rowStride < static_cast<int32_t>(width) || y.pixelStride != 1) {
        ReleasePlane(y);
        return nullptr;
    }
    for (uint32_t row = 0; row < height; ++row) {
        std::memcpy(owner->data() + static_cast<size_t>(row) * width,
            static_cast<const uint8_t*>(y.data) + static_cast<size_t>(row) * y.rowStride, width);
    }
    ReleasePlane(y);
    uint8_t* chroma = owner->data() + lumaBytes;
    const uint32_t pairs = width / 2;
    if (uvType != 0) {
        Plane uv {};
        if (!ReadPlane(image, uvType, uv)) {
            return nullptr;
        }
        if (uv.rowStride < static_cast<int32_t>(width) || uv.pixelStride != 2) {
            ReleasePlane(uv);
            return nullptr;
        }
        for (uint32_t row = 0; row < height / 2; ++row) {
            const uint8_t* source = static_cast<const uint8_t*>(uv.data) +
                static_cast<size_t>(row) * uv.rowStride;
            uint8_t* target = chroma + static_cast<size_t>(row) * width;
            for (uint32_t pair = 0; pair < pairs; ++pair) {
                target[pair * 2] = source[pair * 2 + 1];
                target[pair * 2 + 1] = source[pair * 2];
            }
        }
        ReleasePlane(uv);
        shape = "nv21";
    } else {
        Plane u {};
        Plane v {};
        if (!ReadPlane(image, uType, u) || !ReadPlane(image, vType, v)) {
            ReleasePlane(u);
            ReleasePlane(v);
            return nullptr;
        }
        if (u.rowStride < static_cast<int32_t>(pairs) || v.rowStride < static_cast<int32_t>(pairs) ||
            u.pixelStride != 1 || v.pixelStride != 1) {
            ReleasePlane(u);
            ReleasePlane(v);
            return nullptr;
        }
        for (uint32_t row = 0; row < height / 2; ++row) {
            const uint8_t* sourceU = static_cast<const uint8_t*>(u.data) +
                static_cast<size_t>(row) * u.rowStride;
            const uint8_t* sourceV = static_cast<const uint8_t*>(v.data) +
                static_cast<size_t>(row) * v.rowStride;
            uint8_t* target = chroma + static_cast<size_t>(row) * width;
            for (uint32_t pair = 0; pair < pairs; ++pair) {
                target[pair * 2] = sourceU[pair];
                target[pair * 2 + 1] = sourceV[pair];
            }
        }
        ReleasePlane(u);
        ReleasePlane(v);
        shape = "planar";
    }
    return owner;
}

// What a frame or still callback delivers, kept apart from the session object
// so a callback a camera thread is running cannot reach a released session.
struct Sink {
    std::mutex lock;
    bool live = true;
    CameraSessionDelegate* delegate = nullptr;
    size_t camera = 0;

    void Close() {
        std::lock_guard<std::mutex> guard(lock);
        live = false;
    }
};

struct FrameSink final : Sink {
    void Deliver(CameraFrame frame) {
        std::lock_guard<std::mutex> guard(lock);
        if (!live)
            return;
        delegate->cameraFrame(camera, std::move(frame));
    }
};

struct StillSink final : Sink {
    uint64_t token = 0;

    void Deliver(CameraStillResult result) {
        std::lock_guard<std::mutex> guard(lock);
        if (!live)
            return;
        delegate->cameraStill(camera, std::move(result));
    }
};

// The callback registries: the native receiver and photo output callbacks
// carry no user data, so the frame or still they belong to is found by the
// object the platform hands back.
std::mutex gSinkLock;
std::map<OH_ImageReceiverNative*, std::shared_ptr<FrameSink>> gFrameSinks;
std::map<Camera_PhotoOutput*, std::shared_ptr<StillSink>> gStillSinks;

// The first frames say what the camera actually delivers, once per stream.
std::atomic<unsigned> gFrameLogs{0};
std::atomic<unsigned> gImageArrivals{0};
std::atomic<unsigned> gPreviewEvents{0};

void OnSessionError(Camera_CaptureSession* session, Camera_ErrorCode code)
{
    (void)session;
    OH_LOG_Print(LOG_APP, LOG_ERROR, 0, Tag, "session_error=%{public}d", static_cast<int>(code));
}

void OnPreviewFrameStart(Camera_PreviewOutput* output)
{
    (void)output;
    if (gPreviewEvents.fetch_add(1) < 6)
        OH_LOG_Print(LOG_APP, LOG_INFO, 0, Tag, "preview_frame_start");
}

void OnPreviewFrameEnd(Camera_PreviewOutput* output, int32_t count)
{
    (void)output;
    (void)count;
    if (gPreviewEvents.fetch_add(1) < 6)
        OH_LOG_Print(LOG_APP, LOG_INFO, 0, Tag, "preview_frame_end=%{public}d", static_cast<int>(count));
}

void OnPreviewError(Camera_PreviewOutput* output, Camera_ErrorCode code)
{
    (void)output;
    OH_LOG_Print(LOG_APP, LOG_ERROR, 0, Tag, "preview_error=%{public}d", static_cast<int>(code));
}

void OnImageArrival(OH_ImageReceiverNative* receiver)
{
    const unsigned arrival = gImageArrivals.fetch_add(1);
    if (arrival < 4)
        OH_LOG_Print(LOG_APP, LOG_INFO, 0, Tag, "image_arrival=%{public}u", arrival);
    OH_ImageNative* image = nullptr;
    if (OH_ImageReceiverNative_ReadNextImage(receiver, &image) != IMAGE_SUCCESS || image == nullptr) {
        if (arrival < 4)
            OH_LOG_Print(LOG_APP, LOG_ERROR, 0, Tag, "image_unavailable=%{public}u", arrival);
        return;
    }
    std::shared_ptr<FrameSink> sink;
    {
        std::lock_guard<std::mutex> guard(gSinkLock);
        const auto found = gFrameSinks.find(receiver);
        if (found != gFrameSinks.end())
            sink = found->second;
    }
    if (sink) {
        uint32_t width = 0, height = 0;
        std::string shape;
        auto owner = CopyFrame(image, width, height, shape);
        if (owner) {
            if (gFrameLogs.fetch_add(1) < 4) {
                OH_LOG_Print(LOG_APP, LOG_INFO, 0, Tag,
                    "frame=\"%{public}s\" size=%{public}ux%{public}u", shape.c_str(), width, height);
            }
            CameraFrame frame;
            frame.width = width;
            frame.height = height;
            frame.luma = std::span<const uint8_t>(owner->data(), static_cast<size_t>(width) * height);
            frame.lumaStride = width;
            frame.chroma = std::span<const uint8_t>(owner->data() + static_cast<size_t>(width) * height,
                static_cast<size_t>(width) * height / 2);
            frame.chromaStride = width;
            frame.owner = owner;
            int64_t timestamp = 0;
            frame.timestampNanoseconds =
                OH_ImageNative_GetTimestamp(image, &timestamp) == IMAGE_SUCCESS && timestamp > 0 ?
                static_cast<uint64_t>(timestamp) : MonotonicNow();
            frame.exposure.ae = CameraControlState::converged;
            frame.exposure.af = CameraControlState::converged;
            frame.exposure.awb = CameraControlState::converged;
            frame.exposure.zoomRatio = 1.0f;
            frame.exposure.activeCamera = static_cast<uint32_t>(sink->camera);
            sink->Deliver(std::move(frame));
        }
    }
    OH_ImageNative_Release(image);
}

// Takes the still with the turn that returns the platform's photo to the
// camera's own frame, and unmirrored. The platform's still is the camera's
// frame turned by the camera's angle (upright in the device's natural
// direction), and the setting's rotation turns the picture again; the guest
// carries the camera's angle in its static metadata and turns the picture
// itself, as it turns its preview frames, so the still is asked for with the
// inverse of the angle. The measured platform composes the two turns this
// way; the frame is the preview's and the size the profile's.
Camera_ImageRotation StillRotation(std::uint32_t orientation) {
    switch (orientation % 360) {
    case 90:
        return IAMGE_ROTATION_270;
    case 180:
        return IAMGE_ROTATION_180;
    case 270:
        return IAMGE_ROTATION_90;
    default:
        return IAMGE_ROTATION_0;
    }
}

bool CapturePhoto(Camera_PhotoOutput* photo, Camera_ImageRotation rotation) {
    Camera_PhotoCaptureSetting setting {};
    setting.quality = QUALITY_LEVEL_HIGH;
    setting.rotation = rotation;
    setting.mirror = false;
    return OH_PhotoOutput_Capture_WithCaptureSetting(photo, setting) == CAMERA_OK;
}

void OnPhotoAvailable(Camera_PhotoOutput* output, OH_PhotoNative* photo) {
    if (photo == nullptr)
        return;
    std::shared_ptr<StillSink> sink;
    {
        std::lock_guard<std::mutex> guard(gSinkLock);
        const auto found = gStillSinks.find(output);
        if (found != gStillSinks.end())
            sink = found->second;
    }
    CameraStillResult result;
    if (sink)
        result.token = sink->token;
    OH_ImageNative* image = nullptr;
    if (OH_PhotoNative_GetMainImage(photo, &image) == CAMERA_OK && image != nullptr) {
        std::vector<uint32_t> types;
        if (ReadComponents(image, types)) {
            // The main image is one buffer whose component names the encoded
            // format. Take the JPEG component where it is named and the first
            // component otherwise, as the camera's own sample does.
            std::uint32_t component = 0;
            if (std::find(types.begin(), types.end(), ComponentJpeg) != types.end())
                component = ComponentJpeg;
            else if (!types.empty())
                component = types.front();
            static std::atomic<unsigned> photoLogs{0};
            if (photoLogs.fetch_add(1) < 4) {
                std::string text;
                for (const uint32_t type : types)
                    text += std::to_string(type) + " ";
                OH_LOG_Print(LOG_APP, LOG_INFO, 0, Tag,
                    "photo components=\"%{public}s\" read=%{public}u", text.c_str(), component);
            }
            Plane plane {};
            if (component != 0 && ReadPlane(image, component, plane)) {
                result.jpeg.assign(static_cast<const uint8_t*>(plane.data),
                    static_cast<const uint8_t*>(plane.data) + plane.size);
                ReleasePlane(plane);
            }
        }
        OH_ImageNative_Release(image);
    }
    result.ok = !result.jpeg.empty();
    const JpegFrame frame = result.ok ? ReadJpegFrame(result.jpeg.data(), result.jpeg.size()) : JpegFrame {};
    if (result.ok && dumpWanted()) {
        const uint32_t number = gStillDumped.fetch_add(1);
        dumpFile("ohos-still-" + std::to_string(number) + ".jpg", result.jpeg.data(), result.jpeg.size());
    }
    OH_LOG_Print(LOG_APP, LOG_INFO, 0, Tag,
        "still bytes=%{public}u ok=%{public}d frame=%{public}ux%{public}u exif=%{public}u token=%{public}llu",
        static_cast<uint32_t>(result.jpeg.size()), result.ok ? 1 : 0, frame.width, frame.height,
        static_cast<uint32_t>(frame.orientation), static_cast<unsigned long long>(result.token));
    // The camera framework owns the photo the callback carries; releasing it
    // releases the same NativeImage a second time.
    if (sink)
        sink->Deliver(std::move(result));
}

class OhosCamera;

class OhosSession final : public CameraSession {
public:
    OhosSession(OhosCamera& camera, CameraSessionDelegate& delegate) : camera_(camera), delegate_(delegate) {}
    ~OhosSession() override { stop(); }

    bool startVideo(std::size_t camera, std::uint32_t width, std::uint32_t height,
        std::uint32_t frameRate) override;
    void stopVideo(std::size_t camera) override;
    void apply(std::size_t camera, const CameraSettings& settings) override;
    bool takeStill(std::size_t camera, const CameraStillRequest& request) override;
    void stop() override;

private:
    struct Capture {
        Camera_Input* input = nullptr;
        Camera_CaptureSession* session = nullptr;
        Camera_PreviewOutput* preview = nullptr;
        OH_ImageReceiverNative* receiver = nullptr;
        std::shared_ptr<FrameSink> frames;
        Camera_PhotoOutput* photo = nullptr;
        std::shared_ptr<StillSink> still;
        std::uint32_t previewWidth = 0;
        std::uint32_t previewHeight = 0;
        std::uint32_t stillWidth = 0;
        std::uint32_t stillHeight = 0;
        std::uint64_t generation = 0;
        bool started = false;
    };

    bool Build(std::size_t index, std::uint32_t previewWidth, std::uint32_t previewHeight,
        std::uint32_t stillWidth, std::uint32_t stillHeight, std::uint64_t token, bool wantStill);
    void Release(std::size_t index);
    void ReleaseAll();

    OhosCamera& camera_;
    CameraSessionDelegate& delegate_;
    std::map<std::size_t, Capture> captures_;
    float zoom_ = 1.0f;
    bool stopped_ = false;
};

class OhosCamera final : public Camera {
public:
    OhosCamera();
    ~OhosCamera() override;

    std::vector<CameraInfo> cameras() const override { return infos_; }
    std::vector<std::vector<std::size_t>> concurrentSets() const override { return {}; }
    std::string hostModel() const override { return "ohos"; }
    std::uint64_t now() const noexcept override { return MonotonicNow(); }
    std::unique_ptr<Nv12Transformer> makeFrameTransformer() const override
    {
        return makePortableNv12Transformer();
    }
    std::unique_ptr<CameraSession> openSession(CameraSessionDelegate& delegate) override
    {
        return std::make_unique<OhosSession>(*this, delegate);
    }

    Camera_Manager* manager() const noexcept { return manager_; }
    std::size_t cameraCount() const noexcept { return infos_.size(); }
    // The host device behind a guest camera in the host's fold state now;
    // Refresh() keeps the mapping current.
    const Camera_Device& device(std::size_t index) const { return entries_[index].device; }
    const std::vector<CameraVideoFormat>& videoFormats(std::size_t index) const
    {
        return entries_[index].currentVideoFormats;
    }
    bool currentStillSize(std::size_t index, std::uint32_t width, std::uint32_t height) const
    {
        for (const CameraStillSize& size : entries_[index].currentStillSizes) {
            if (size.width == width && size.height == height)
                return true;
        }
        return false;
    }
    // A fold may put another host device behind a guest camera; a session
    // compares this to the generation it was built in.
    std::uint64_t generation() const noexcept { return generation_; }
    // Re-reads the host's camera set: a foldable host lists another set for
    // each fold state. True when a camera moved to another device.
    bool Refresh();
    const CameraInfo& info(std::size_t index) const { return infos_[index]; }

private:
    struct Entry {
        Camera_Device device {};
        Camera_Position position {CAMERA_POSITION_UNSPECIFIED};
        // The platform's angle from the camera's frame to the host's natural
        // direction, the same in every fold state: what the guest turns the
        // camera's pictures by.
        std::uint32_t orientation {};
        std::uint32_t pixelWidth {};
        std::uint32_t pixelHeight {};
        // What the camera states of its sensor's pixel array, for the log.
        std::uint32_t arrayWidth {};
        std::uint32_t arrayHeight {};
        // What the guest is offered: discovery's list, kept for the camera's
        // life so the guest's view does not change under a fold.
        std::vector<CameraVideoFormat> videoFormats;
        std::vector<CameraStillSize> stillSizes;
        // What the device the host lists now makes; a fold may put another
        // device behind the same guest camera.
        std::vector<CameraVideoFormat> currentVideoFormats;
        std::vector<CameraStillSize> currentStillSizes;
    };

    struct DeviceSet {
        Camera_Device* devices = nullptr;
        std::uint32_t count = 0;
    };

    void Discover();

    Camera_Manager* manager_ = nullptr;
    // Every set discovery and refresh received stays valid for the camera's
    // life: an entry points into the set of the state it was resolved in, and
    // a session built there may still hold its input.
    std::vector<DeviceSet> deviceSets_;
    std::uint64_t generation_ = 0;
    std::vector<Entry> entries_;
    std::vector<CameraInfo> infos_;
};

void AddVideoFormat(std::vector<CameraVideoFormat>& formats, std::uint32_t width, std::uint32_t height) {
    for (const CameraVideoFormat& format : formats) {
        if (format.width == width && format.height == height)
            return;
    }
    formats.push_back(CameraVideoFormat {width, height, 1, 30, false});
}

void AddStillSize(std::vector<CameraStillSize>& sizes, std::uint32_t width, std::uint32_t height) {
    for (const CameraStillSize& size : sizes) {
        if (size.width == width && size.height == height)
            return;
    }
    sizes.push_back(CameraStillSize {width, height});
}

// Reads what a device makes within the layout's tier: preview formats up to
// 1080p and JPEG sizes within the tier's limits, smallest first. False when
// the device makes no preview format or no still size of the tier.
bool ReadFormats(const Camera_Device& device, Camera_Position position, Camera_Manager* manager,
    std::vector<CameraVideoFormat>& videoFormats, std::vector<CameraStillSize>& stillSizes)
{
    videoFormats.clear();
    stillSizes.clear();
    Camera_OutputCapability* capability = nullptr;
    if (OH_CameraManager_GetSupportedCameraOutputCapability(manager, &device, &capability) != CAMERA_OK ||
        capability == nullptr)
        return false;
    for (std::uint32_t slot = 0; slot < capability->previewProfilesSize; ++slot) {
        const Camera_Profile* profile = capability->previewProfiles[slot];
        if (profile == nullptr || profile->format != FormatYuv420Sp)
            continue;
        const std::uint32_t width = profile->size.width;
        const std::uint32_t height = profile->size.height;
        if (width == 0 || height == 0 || static_cast<std::uint64_t>(width) * height > PreviewPixels)
            continue;
        AddVideoFormat(videoFormats, width, height);
    }
    const std::uint64_t stillLimit = position == CAMERA_POSITION_FRONT ? FrontStillPixels : BackStillPixels;
    for (std::uint32_t slot = 0; slot < capability->photoProfilesSize; ++slot) {
        const Camera_Profile* profile = capability->photoProfiles[slot];
        if (profile == nullptr || profile->format != FormatJpeg)
            continue;
        const std::uint32_t width = profile->size.width;
        const std::uint32_t height = profile->size.height;
        const std::uint64_t pixels = static_cast<std::uint64_t>(width) * height;
        if (pixels == 0 || pixels > stillLimit)
            continue;
        AddStillSize(stillSizes, width, height);
    }
    OH_CameraManager_DeleteSupportedCameraOutputCapability(manager, capability);
    std::sort(videoFormats.begin(), videoFormats.end(),
        [](const CameraVideoFormat& left, const CameraVideoFormat& right) {
            return left.width * left.height < right.width * right.height;
        });
    std::sort(stillSizes.begin(), stillSizes.end(),
        [](const CameraStillSize& left, const CameraStillSize& right) {
            return static_cast<std::uint64_t>(left.width) * left.height <
                static_cast<std::uint64_t>(right.width) * right.height;
        });
    return !videoFormats.empty() && !stillSizes.empty();
}

OhosCamera::OhosCamera()
{
    Discover();
}

OhosCamera::~OhosCamera()
{
    if (manager_ != nullptr) {
        for (const DeviceSet& set : deviceSets_)
            OH_CameraManager_DeleteSupportedCameras(manager_, set.devices, set.count);
        OH_Camera_DeleteCameraManager(manager_);
    }
}

void OhosCamera::Discover()
{
    if (OH_Camera_GetCameraManager(&manager_) != CAMERA_OK || manager_ == nullptr) {
        OH_LOG_Print(LOG_APP, LOG_ERROR, 0, Tag, "camera_manager=unavailable");
        manager_ = nullptr;
        return;
    }
    Camera_Device* devices = nullptr;
    std::uint32_t count = 0;
    if (OH_CameraManager_GetSupportedCameras(manager_, &devices, &count) != CAMERA_OK ||
        devices == nullptr || count == 0) {
        OH_LOG_Print(LOG_APP, LOG_ERROR, 0, Tag, "cameras=unavailable");
        return;
    }
    deviceSets_.push_back(DeviceSet {devices, count});
    // The bf-small layout describes one back camera and one front camera. A
    // host that exposes several lenses behind one position keeps the first
    // camera of each position; the others are lenses of the same layout and
    // the image has no camera for them.
    bool haveBack = false;
    bool haveFront = false;
    for (std::uint32_t index = 0; index < count; ++index) {
        const Camera_Device& device = devices[index];
        if (device.cameraPosition != CAMERA_POSITION_BACK && device.cameraPosition != CAMERA_POSITION_FRONT)
            continue;
        bool& present = device.cameraPosition == CAMERA_POSITION_BACK ? haveBack : haveFront;
        if (present)
            continue;
        Entry entry;
        entry.device = device;
        entry.position = device.cameraPosition;
        // The platform's angle, the same in every fold state: the system turns
        // its capture to keep it so. The lossless path hands that turn to the
        // application, which the guest's static metadata cannot follow.
        OH_CameraDevice_GetCameraOrientation(&entry.device, &entry.orientation);
        // OH_CameraDevice_GetSensorPixelArraySize is not declared by this SDK
        // (6.1.0.818); the array extent is only used by the log below.
        if (!ReadFormats(entry.device, entry.position, manager_, entry.videoFormats, entry.stillSizes)) {
            OH_LOG_Print(LOG_APP, LOG_WARN, 0, Tag,
                "camera_skipped index=%{public}u previews=%{public}u stills=%{public}u", index,
                static_cast<std::uint32_t>(entry.videoFormats.size()),
                static_cast<std::uint32_t>(entry.stillSizes.size()));
            continue;
        }
        // The list the guest is offered stays as discovery found it: a fold
        // may put another device of the same position behind this camera, and
        // the guest cannot re-enumerate its own provider.
        entry.currentVideoFormats = entry.videoFormats;
        entry.currentStillSizes = entry.stillSizes;
        entry.pixelWidth = entry.stillSizes.back().width;
        entry.pixelHeight = entry.stillSizes.back().height;
        std::string previewText;
        for (std::size_t slot = 0; slot < entry.videoFormats.size(); ++slot)
            previewText += std::to_string(entry.videoFormats[slot].width) + "x" +
                std::to_string(entry.videoFormats[slot].height) + " ";
        std::string stillText;
        for (std::size_t slot = 0; slot < entry.stillSizes.size(); ++slot)
            stillText += std::to_string(entry.stillSizes[slot].width) + "x" +
                std::to_string(entry.stillSizes[slot].height) + " ";
        OH_LOG_Print(LOG_APP, LOG_INFO, 0, Tag,
            "formats id=%{public}s previews=\"%{public}s\" stills=\"%{public}s\"",
            device.cameraId != nullptr ? device.cameraId : "", previewText.c_str(), stillText.c_str());
        entries_.push_back(std::move(entry));
        present = true;
    }
    std::stable_sort(entries_.begin(), entries_.end(), [](const Entry& left, const Entry& right) {
        return left.position == CAMERA_POSITION_BACK && right.position != CAMERA_POSITION_BACK;
    });
    for (const Entry& entry : entries_) {
        CameraInfo info;
        // The host's stable name for the camera, not its device id: a
        // foldable host names another device for the same position in another
        // fold state, and the guest's camera keeps one identity for its life.
        info.identifier = entry.position == CAMERA_POSITION_FRONT ? "front" : "back";
        info.position = entry.position == CAMERA_POSITION_FRONT ? CameraPosition::front : CameraPosition::back;
        info.lens = CameraLensKind::wide;
        info.autofocus = entry.position == CAMERA_POSITION_BACK;
        info.pixelArrayWidth = entry.pixelWidth;
        info.pixelArrayHeight = entry.pixelHeight;
        info.horizontalFieldOfView = 65.0f;
        info.sensorOrientation = entry.orientation;
        info.zoomMinimum = 1.0f;
        info.zoomMaximum = 4.0f;
        info.videoFormats = entry.videoFormats;
        info.stillSizes = entry.stillSizes;
        infos_.push_back(std::move(info));
        OH_LOG_Print(LOG_APP, LOG_INFO, 0, Tag,
            "camera id=%{public}s front=%{public}d orientation=%{public}u "
            "array=%{public}ux%{public}u previews=%{public}u stills=%{public}u",
            entry.device.cameraId != nullptr ? entry.device.cameraId : "",
            entry.position == CAMERA_POSITION_FRONT ? 1 : 0, entry.orientation,
            entry.arrayWidth, entry.arrayHeight,
            static_cast<std::uint32_t>(entry.videoFormats.size()),
            static_cast<std::uint32_t>(entry.stillSizes.size()));
    }
    OH_LOG_Print(LOG_APP, LOG_INFO, 0, Tag, "cameras=%{public}u devices=%{public}u",
        static_cast<std::uint32_t>(infos_.size()), count);
}

bool OhosCamera::Refresh()
{
    if (manager_ == nullptr || entries_.empty())
        return false;
    Camera_Device* devices = nullptr;
    std::uint32_t count = 0;
    if (OH_CameraManager_GetSupportedCameras(manager_, &devices, &count) != CAMERA_OK ||
        devices == nullptr || count == 0) {
        OH_LOG_Print(LOG_APP, LOG_WARN, 0, Tag, "refresh=cameras_unavailable");
        return false;
    }
    bool moved = false;
    for (std::size_t index = 0; index < entries_.size(); ++index) {
        Entry& entry = entries_[index];
        const Camera_Device* found = nullptr;
        for (std::uint32_t slot = 0; slot < count; ++slot) {
            if (devices[slot].cameraPosition == entry.position) {
                found = &devices[slot];
                break;
            }
        }
        if (found == nullptr)
            continue;
        const bool same = entry.device.cameraId != nullptr && found->cameraId != nullptr &&
            std::strcmp(entry.device.cameraId, found->cameraId) == 0;
        if (same)
            continue;
        OH_LOG_Print(LOG_APP, LOG_INFO, 0, Tag,
            "camera_remap front=%{public}d from=%{public}s to=%{public}s",
            entry.position == CAMERA_POSITION_FRONT ? 1 : 0,
            entry.device.cameraId != nullptr ? entry.device.cameraId : "",
            found->cameraId != nullptr ? found->cameraId : "");
        entry.device = *found;
        std::uint32_t angle = 0;
        if (OH_CameraDevice_GetCameraOrientation(&entry.device, &angle) == CAMERA_OK &&
            angle != entry.orientation) {
            // The guest's camera holds the angle discovery told it; a host
            // whose angle moves with its fold state breaks that contract.
            OH_LOG_Print(LOG_APP, LOG_ERROR, 0, Tag,
                "camera_angle_changed front=%{public}d declared=%{public}u host=%{public}u",
                entry.position == CAMERA_POSITION_FRONT ? 1 : 0, entry.orientation, angle);
        }
        if (!ReadFormats(entry.device, entry.position, manager_, entry.currentVideoFormats,
                entry.currentStillSizes))
            OH_LOG_Print(LOG_APP, LOG_WARN, 0, Tag, "camera_formats=unavailable front=%{public}d",
                entry.position == CAMERA_POSITION_FRONT ? 1 : 0);
        moved = true;
    }
    if (moved) {
        // The set stays alive for the entries that point into it.
        deviceSets_.push_back(DeviceSet {devices, count});
        ++generation_;
    } else {
        OH_CameraManager_DeleteSupportedCameras(manager_, devices, count);
    }
    return moved;
}

bool OhosSession::startVideo(std::size_t camera, std::uint32_t width, std::uint32_t height,
    std::uint32_t frameRate)
{
    (void)frameRate;
    if (stopped_ || camera >= camera_.cameraCount() || width == 0 || height == 0)
        return false;
    // A fold may put another host device behind this camera; the guest asks
    // the same stream of the same camera.
    camera_.Refresh();
    // The guest's stream size is a standard size within the largest platform
    // format; the camera runs the smallest format that covers it and the
    // device transforms that frame into the stream's size and shape.
    std::uint32_t formatWidth = 0;
    std::uint32_t formatHeight = 0;
    std::uint64_t formatArea = UINT64_MAX;
    for (const CameraVideoFormat& format : camera_.videoFormats(camera)) {
        if (format.width < width || format.height < height)
            continue;
        const std::uint64_t area = static_cast<std::uint64_t>(format.width) * format.height;
        if (area < formatArea) {
            formatArea = area;
            formatWidth = format.width;
            formatHeight = format.height;
        }
    }
    if (formatArea == UINT64_MAX)
        return false;
    const auto found = captures_.find(camera);
    if (found != captures_.end() && found->second.preview != nullptr &&
        found->second.previewWidth == formatWidth && found->second.previewHeight == formatHeight &&
        found->second.generation == camera_.generation() && found->second.started)
        return true;
    return Build(camera, formatWidth, formatHeight, 0, 0, 0, false);
}

void OhosSession::stopVideo(std::size_t camera)
{
    Release(camera);
}

bool OhosSession::takeStill(std::size_t camera, const CameraStillRequest& request)
{
    if (stopped_ || camera >= camera_.cameraCount() || request.raw || request.jpegWidth == 0 ||
        request.jpegHeight == 0)
        return false;
    // A fold may put another host device behind this camera; the guest asks
    // the same still of the same camera.
    camera_.Refresh();
    bool known = false;
    for (const CameraStillSize& size : camera_.info(camera).stillSizes) {
        if (size.width == request.jpegWidth && size.height == request.jpegHeight) {
            known = true;
            break;
        }
    }
    if (!known) {
        OH_LOG_Print(LOG_APP, LOG_WARN, 0, Tag,
            "still_size=unknown camera=%{public}u size=%{public}ux%{public}u",
            static_cast<std::uint32_t>(camera), request.jpegWidth, request.jpegHeight);
        return false;
    }
    // The device the host lists now makes the still at this size, or the
    // request cannot be served: the layout the guest was offered stays the
    // same across fold states, and this logs a host whose two states differ.
    if (!camera_.currentStillSize(camera, request.jpegWidth, request.jpegHeight)) {
        OH_LOG_Print(LOG_APP, LOG_WARN, 0, Tag,
            "still_size=unavailable camera=%{public}u size=%{public}ux%{public}u",
            static_cast<std::uint32_t>(camera), request.jpegWidth, request.jpegHeight);
        return false;
    }
    const auto found = captures_.find(camera);
    if (found != captures_.end() && found->second.photo != nullptr && found->second.started &&
        found->second.stillWidth == request.jpegWidth && found->second.stillHeight == request.jpegHeight &&
        found->second.generation == camera_.generation()) {
        OH_LOG_Print(LOG_APP, LOG_INFO, 0, Tag,
            "still_start camera=%{public}u token=%{public}llu size=%{public}ux%{public}u reuse=1",
            static_cast<std::uint32_t>(camera), static_cast<unsigned long long>(request.token),
            request.jpegWidth, request.jpegHeight);
        auto sink = std::make_shared<StillSink>();
        sink->delegate = &delegate_;
        sink->camera = camera;
        sink->token = request.token;
        {
            std::lock_guard<std::mutex> guard(gSinkLock);
            gStillSinks[found->second.photo] = sink;
        }
        found->second.still = sink;
        return CapturePhoto(found->second.photo, StillRotation(camera_.info(camera).sensorOrientation));
    }
    std::uint32_t previewWidth = 0;
    std::uint32_t previewHeight = 0;
    if (found != captures_.end() && found->second.preview != nullptr) {
        previewWidth = found->second.previewWidth;
        previewHeight = found->second.previewHeight;
    }
    if (!Build(camera, previewWidth, previewHeight, request.jpegWidth, request.jpegHeight, request.token, true))
        return false;
    OH_LOG_Print(LOG_APP, LOG_INFO, 0, Tag,
        "still_start camera=%{public}u token=%{public}llu size=%{public}ux%{public}u reuse=0",
        static_cast<std::uint32_t>(camera), static_cast<unsigned long long>(request.token),
        request.jpegWidth, request.jpegHeight);
    const auto built = captures_.find(camera);
    if (built == captures_.end() || built->second.photo == nullptr)
        return false;
    return CapturePhoto(built->second.photo, StillRotation(camera_.info(camera).sensorOrientation));
}

bool OhosSession::Build(std::size_t index, std::uint32_t previewWidth, std::uint32_t previewHeight,
    std::uint32_t stillWidth, std::uint32_t stillHeight, std::uint64_t token, bool wantStill)
{
    Release(index);
    Camera_Input* input = nullptr;
    if (OH_CameraManager_CreateCameraInput(camera_.manager(), &camera_.device(index), &input) != CAMERA_OK ||
        input == nullptr) {
        OH_LOG_Print(LOG_APP, LOG_ERROR, 0, Tag, "input=unavailable camera=%{public}u",
            static_cast<std::uint32_t>(index));
        return false;
    }
    if (OH_CameraInput_Open(input) != CAMERA_OK) {
        OH_LOG_Print(LOG_APP, LOG_ERROR, 0, Tag, "input_open=failed camera=%{public}u",
            static_cast<std::uint32_t>(index));
        OH_CameraInput_Release(input);
        return false;
    }
    Camera_CaptureSession* session = nullptr;
    if (OH_CameraManager_CreateCaptureSession(camera_.manager(), &session) != CAMERA_OK || session == nullptr) {
        OH_CameraInput_Release(input);
        return false;
    }
    CaptureSession_Callbacks sessionCallbacks {};
    sessionCallbacks.onError = OnSessionError;
    OH_CaptureSession_RegisterCallback(session, &sessionCallbacks);
    Capture capture;
    capture.input = input;
    capture.session = session;
    capture.generation = camera_.generation();
    bool ok = true;
    if (previewWidth != 0 && previewHeight != 0) {
        OH_ImageReceiverOptions* options = nullptr;
        if (OH_ImageReceiverOptions_Create(&options) != IMAGE_SUCCESS || options == nullptr) {
            ok = false;
        } else {
            Image_Size size {previewWidth, previewHeight};
            OH_ImageReceiverOptions_SetSize(options, size);
            OH_ImageReceiverOptions_SetCapacity(options, 4);
            OH_ImageReceiverNative* receiver = nullptr;
            if (OH_ImageReceiverNative_Create(options, &receiver) != IMAGE_SUCCESS || receiver == nullptr) {
                ok = false;
            } else {
                capture.receiver = receiver;
                auto sink = std::make_shared<FrameSink>();
                sink->delegate = &delegate_;
                sink->camera = index;
                capture.frames = sink;
                {
                    std::lock_guard<std::mutex> guard(gSinkLock);
                    gFrameSinks[receiver] = sink;
                }
                if (OH_ImageReceiverNative_On(receiver, OnImageArrival) != IMAGE_SUCCESS) {
                    ok = false;
                } else {
                    std::uint64_t surface = 0;
                    if (OH_ImageReceiverNative_GetReceivingSurfaceId(receiver, &surface) != IMAGE_SUCCESS) {
                        ok = false;
                    } else {
                        Camera_Profile profile {FormatYuv420Sp, {previewWidth, previewHeight}};
                        Camera_PreviewOutput* preview = nullptr;
                        const std::string surfaceText = std::to_string(surface);
                        if (OH_CameraManager_CreatePreviewOutput(camera_.manager(), &profile, surfaceText.c_str(),
                                &preview) != CAMERA_OK || preview == nullptr) {
                            ok = false;
                        } else {
                            PreviewOutput_Callbacks previewCallbacks {};
                            previewCallbacks.onFrameStart = OnPreviewFrameStart;
                            previewCallbacks.onFrameEnd = OnPreviewFrameEnd;
                            previewCallbacks.onError = OnPreviewError;
                            OH_PreviewOutput_RegisterCallback(preview, &previewCallbacks);
                            capture.preview = preview;
                            capture.previewWidth = previewWidth;
                            capture.previewHeight = previewHeight;
                        }
                    }
                }
            }
            OH_ImageReceiverOptions_Release(options);
        }
    }
    if (ok && wantStill) {
        Camera_Profile profile {FormatJpeg, {stillWidth, stillHeight}};
        Camera_PhotoOutput* photo = nullptr;
        if (OH_CameraManager_CreatePhotoOutputWithoutSurface(camera_.manager(), &profile, &photo) != CAMERA_OK ||
            photo == nullptr) {
            ok = false;
        } else {
            capture.photo = photo;
            capture.stillWidth = stillWidth;
            capture.stillHeight = stillHeight;
            auto sink = std::make_shared<StillSink>();
            sink->delegate = &delegate_;
            sink->camera = index;
            sink->token = token;
            capture.still = sink;
            {
                std::lock_guard<std::mutex> guard(gSinkLock);
                gStillSinks[photo] = sink;
            }
            if (OH_PhotoOutput_RegisterPhotoAvailableCallback(photo, OnPhotoAvailable) != CAMERA_OK)
                ok = false;
        }
    }
    if (ok) {
        ok = OH_CaptureSession_BeginConfig(session) == CAMERA_OK &&
            OH_CaptureSession_AddInput(session, input) == CAMERA_OK &&
            (capture.preview == nullptr || OH_CaptureSession_AddPreviewOutput(session, capture.preview) == CAMERA_OK) &&
            (capture.photo == nullptr || OH_CaptureSession_AddPhotoOutput(session, capture.photo) == CAMERA_OK) &&
            OH_CaptureSession_CommitConfig(session) == CAMERA_OK &&
            OH_CaptureSession_Start(session) == CAMERA_OK;
        capture.started = ok;
    }
    if (!ok) {
        OH_LOG_Print(LOG_APP, LOG_ERROR, 0, Tag, "session=failed camera=%{public}u preview=%{public}ux%{public}u",
            static_cast<std::uint32_t>(index), previewWidth, previewHeight);
        // The order the platform's capture sample releases in: the input
        // first, then the outputs, the session last. OH_CameraInput_Release
        // closes the camera and is not paired with OH_CameraInput_Close.
        OH_CameraInput_Release(input);
        if (capture.preview != nullptr)
            OH_PreviewOutput_Release(capture.preview);
        if (capture.photo != nullptr) {
            OH_PhotoOutput_UnregisterPhotoAvailableCallback(capture.photo, OnPhotoAvailable);
            {
                std::lock_guard<std::mutex> guard(gSinkLock);
                gStillSinks.erase(capture.photo);
            }
            OH_PhotoOutput_Release(capture.photo);
        }
        if (capture.receiver != nullptr) {
            OH_ImageReceiverNative_Off(capture.receiver);
            {
                std::lock_guard<std::mutex> guard(gSinkLock);
                gFrameSinks.erase(capture.receiver);
            }
            OH_ImageReceiverNative_Release(capture.receiver);
        }
        OH_CaptureSession_Release(session);
        return false;
    }
    if (capture.started && zoom_ != 1.0f)
        OH_CaptureSession_SetZoomRatio(session, zoom_);
    captures_[index] = std::move(capture);
    const Camera_Device& device = camera_.device(index);
    OH_LOG_Print(LOG_APP, LOG_INFO, 0, Tag,
        "session=\"%{public}s\" camera=%{public}u device=%{public}s preview=%{public}ux%{public}u "
        "still=%{public}ux%{public}u",
        wantStill ? "still" : "video", static_cast<std::uint32_t>(index),
        device.cameraId != nullptr ? device.cameraId : "", previewWidth, previewHeight,
        stillWidth, stillHeight);
    return true;
}

void OhosSession::Release(std::size_t index)
{
    const auto found = captures_.find(index);
    if (found == captures_.end())
        return;
    Capture& capture = found->second;
    if (capture.session != nullptr && capture.started)
        OH_CaptureSession_Stop(capture.session);
    // The order the platform's capture sample releases in: the input first,
    // then the outputs, the session last. OH_CameraInput_Release closes the
    // camera and is not paired with OH_CameraInput_Close.
    if (capture.input != nullptr)
        OH_CameraInput_Release(capture.input);
    if (capture.receiver != nullptr) {
        OH_ImageReceiverNative_Off(capture.receiver);
        {
            std::lock_guard<std::mutex> guard(gSinkLock);
            gFrameSinks.erase(capture.receiver);
        }
        if (capture.frames)
            capture.frames->Close();
        OH_ImageReceiverNative_Release(capture.receiver);
    }
    if (capture.photo != nullptr) {
        OH_PhotoOutput_UnregisterPhotoAvailableCallback(capture.photo, OnPhotoAvailable);
        {
            std::lock_guard<std::mutex> guard(gSinkLock);
            gStillSinks.erase(capture.photo);
        }
        if (capture.still)
            capture.still->Close();
        OH_PhotoOutput_Release(capture.photo);
    }
    if (capture.preview != nullptr)
        OH_PreviewOutput_Release(capture.preview);
    if (capture.session != nullptr)
        OH_CaptureSession_Release(capture.session);
    captures_.erase(found);
}

void OhosSession::ReleaseAll()
{
    // Release() erases the capture it closes: take the index again after
    // each call instead of holding an iterator across the erase.
    while (!captures_.empty())
        Release(captures_.begin()->first);
}

void OhosSession::apply(std::size_t camera, const CameraSettings& settings)
{
    if (stopped_ || camera >= camera_.cameraCount())
        return;
    zoom_ = std::clamp(settings.zoomRatio, 1.0f, 4.0f);
    const auto found = captures_.find(camera);
    if (found != captures_.end() && found->second.session != nullptr && found->second.started)
        OH_CaptureSession_SetZoomRatio(found->second.session, zoom_);
}

void OhosSession::stop()
{
    if (stopped_)
        return;
    stopped_ = true;
    ReleaseAll();
}

} // namespace

std::unique_ptr<Camera> makeOhosCamera(std::string dumpDirectory)
{
    if (std::getenv("OHDROID_CAMERA_DUMP") != nullptr && !dumpDirectory.empty()) {
        // The ability cache is private to the application; the application
        // cache beside it is readable by hdc, where the dumps are pulled.
        const std::string ability = "/haps/entry/cache";
        const auto at = dumpDirectory.find(ability);
        if (at != std::string::npos)
            dumpDirectory = dumpDirectory.substr(0, at) + "/cache";
        gDumpDirectory = std::move(dumpDirectory);
    }
    return std::make_unique<OhosCamera>();
}

} // namespace uml::platform

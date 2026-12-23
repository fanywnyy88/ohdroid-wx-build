// SPDX-License-Identifier: GPL-2.0-or-later
//
// The Ohdroid session starts the LineageOS 24 Android guest from the
// pinned Kernarium media: a read-only system disk, a sparse writable data
// disk, the published init_boot ramdisk and the release's kernel command
// line. The first milestone runs the console boot path only; the Virtio-GPU
// scanout follows once the Android graphics HAL is wired.
#include "native_frontend.hpp"
#include "session/worker_camera.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <fcntl.h>
#include <memory>
#include <new>
#include <sstream>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>
#include <vector>

// The guest adb channel's bindings (napi_adb.cpp), the network listener that
// hands adb clients to it (napi_adb_bridge.cpp), and the vibrator HAL's frames
// (napi_haptics.cpp).
void RegisterAdb(napi_env env, napi_value exports);
void RegisterAdbBridge(napi_env env, napi_value exports);
void RegisterHaptics(napi_env env, napi_value exports);
void RegisterGnss(napi_env env, napi_value exports);
void RegisterMotion(napi_env env, napi_value exports);
void RegisterBluetooth(napi_env env, napi_value exports);
void RegisterGamepad(napi_env env, napi_value exports);

namespace {

constexpr const char *SystemDiskName = "android-system.img";
constexpr const char *DataDiskName = "android-data.img";
// Beside the copy of the system disk: the digest of the release image it was
// made from. A different digest re-provisions the disk even at the same size.
constexpr const char *SystemDigestName = "android-system.digest";
#if __has_include("aot-release.h")
#include "aot-release.h"
#endif
// The data disk starts at the release's minimum capacity and only grows;
// the app offers the layout's 4 GiB steps up to its maximum.
constexpr std::uint64_t DataDiskMinBytes = 4ULL << 30;
constexpr std::uint64_t DataDiskMaxBytes = 128ULL << 30;
constexpr std::uint64_t DataDiskStepBytes = 4ULL << 30;
constexpr std::uint64_t GuestMemoryMin = 512ULL << 20;
constexpr std::uint64_t GuestMemoryMax = 8ULL << 30;
constexpr std::size_t CommandLimit = 2048;

// Bytes written and requested by the one provisioning copy. The UI polls the
// ratio while the copy runs on the NAPI worker pool.
std::atomic<std::uint64_t> g_provisionDone{0};
std::atomic<std::uint64_t> g_provisionTotal{0};

bool StartsWith(const std::string &value, const char *prefix)
{
    return value.rfind(prefix, 0) == 0;
}

bool GetMedia(napi_env env, const napi_value *values, int &fd, std::uint64_t &offset,
    std::uint64_t &length)
{
    int32_t descriptor = -1;
    int64_t start = -1, size = 0;
    if (napi_get_value_int32(env, values[0], &descriptor) != napi_ok || descriptor < 0 ||
        napi_get_value_int64(env, values[1], &start) != napi_ok || start < 0 ||
        napi_get_value_int64(env, values[2], &size) != napi_ok || size <= 0)
        return false;
    fd = descriptor;
    offset = static_cast<std::uint64_t>(start);
    length = static_cast<std::uint64_t>(size);
    return true;
}

int ReadCommand(int fd, std::uint64_t offset, std::uint64_t length, std::string &command)
{
    if (length == 0 || length >= CommandLimit + 1)
        return EINVAL;
    command.assign(length, '\0');
    std::size_t readSize = 0;
    while (readSize < length) {
        const auto count = pread(fd, command.data() + readSize, length - readSize,
            static_cast<off_t>(offset + readSize));
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0)
            return count < 0 ? errno : EIO;
        readSize += static_cast<std::size_t>(count);
    }
    if (std::memchr(command.data(), '\0', command.size()))
        return EINVAL;
    return 0;
}

// The release supplies the base command line; the launcher owns the
// console, display density, default time zone and ADB policy.
// A debugging launch (adbForward) lets adbd listen on TCP without the
// authorization prompt; the host side of that channel is the forward below.
int BuildAndroidArguments(const std::string &command, bool adbForward, bool bluetooth, std::int32_t dpi,
    std::string_view bootEdges, std::vector<std::string> &out)
{
    std::istringstream input(command);
    std::vector<std::string> parsed;
    std::string word;
    bool init = false;
    while (input >> word) {
        if (StartsWith(word, "console=") || StartsWith(word, "androidboot.lcd_density=") ||
            StartsWith(word, "androidboot.kernarium.timezone="))
            continue;
        if (StartsWith(word, "androidboot.kernarium.adb_") || StartsWith(word, "androidboot.kernarium.edges="))
            return EINVAL;
        if (word == "init=/init") {
            if (std::exchange(init, true))
                return EINVAL;
        } else if (!StartsWith(word, "androidboot.") && !StartsWith(word, "printk.devkmsg=") &&
            !StartsWith(word, "audit=") && !StartsWith(word, "panic=") &&
            !StartsWith(word, "rcupdate.") && !StartsWith(word, "8250.") &&
            !StartsWith(word, "loop.") && !StartsWith(word, "nbd.") &&
            !StartsWith(word, "virtio_snd.") && !StartsWith(word, "firmware_class.")) {
            return EINVAL;
        }
        parsed.push_back(std::move(word));
    }
    if (!init)
        return EINVAL;
    // The app's own channel to the guest adbd runs over the worker's vsock
    // (port 5555) and exists only inside this process, so the guest leaves its
    // authorization prompt off. The debug switch additionally opens the
    // loopback TCP port for an external adb.
    parsed.emplace_back("androidboot.kernarium.adb_auth=0");
    parsed.emplace_back(adbForward ? "androidboot.kernarium.adb_tcp=1" : "androidboot.kernarium.adb_tcp=0");
    // The image carries the vibrator HAL under this SKU alone: its rc starts
    // the service and the ODM manifest declares it. The App's haptics switch
    // decides whether anything the HAL sends plays.
    parsed.emplace_back("androidboot.product.hardware.sku=haptics");
    // The image's Bluetooth HAL exists only with this property, as its reader
    // takes the literal 1: the App is the LE controller on vsock 5561. Only a
    // start whose Home Bluetooth switch is on serves that stream and passes
    // it; without the property Android starts no Bluetooth at all.
    if (bluetooth)
        parsed.emplace_back("androidboot.kernarium.bluetooth=1");
    // The guest's vendor init publishes the density before the overlay
    // manager checks the display geometry.
    parsed.emplace_back("androidboot.lcd_density=" + std::to_string(dpi));
    // The guest's boot helper seeds the time zone for first-time setup and
    // keeps a different time zone already chosen in Android.
    parsed.emplace_back("androidboot.kernarium.timezone=Asia/Shanghai");
    if (!bootEdges.empty()) {
        if (bootEdges.substr(0, 2) != "1/" || bootEdges.find_first_not_of("0123456789x/l:,-") != std::string_view::npos)
            return EINVAL;
        parsed.emplace_back(std::string("androidboot.kernarium.edges=").append(bootEdges));
    }
    // The camera layout the worker's virtio-video device presents. Android's
    // init starts the lazy camera provider only for a layout it carries.
    parsed.emplace_back(UML_WORKER_CAMERA_LAYOUT_ARGUMENT);
    out = std::move(parsed);
    return 0;
}

int PrepareSystemDisk(const std::string &path)
{
    const int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0)
        return errno;
    struct stat status{};
    int error = 0;
    if (fstat(fd, &status) != 0)
        error = errno;
    else if (!S_ISREG(status.st_mode))
        error = EINVAL;
    else if ((status.st_mode & 0222) && fchmod(fd, S_IRUSR) != 0)
        error = errno;
    close(fd);
    return error;
}

// Reads the digest marker beside the system disk copy; empty when absent.
std::string ReadDigestMarker(const std::string &path)
{
    std::string text;
    const int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return text;
    char bytes[128];
    const ssize_t count = read(fd, bytes, sizeof(bytes));
    close(fd);
    if (count > 0) {
        text.assign(bytes, static_cast<std::size_t>(count));
        while (!text.empty() && (text.back() == '\n' || text.back() == ' '))
            text.pop_back();
    }
    return text;
}

// Writes the digest marker atomically; a failed write leaves the old one.
int WriteDigestMarker(const std::string &path, const std::string &digest)
{
    const std::string temporary = path + ".tmp";
    const int fd = open(temporary.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0)
        return errno;
    const std::string text = digest + "\n";
    ssize_t put;
    do {
        put = write(fd, text.data(), text.size());
    } while (put < 0 && errno == EINTR);
    int error = put == static_cast<ssize_t>(text.size()) ? 0 : (put < 0 ? errno : EIO);
    if (!error && fsync(fd) != 0)
        error = errno;
    if (close(fd) != 0 && !error)
        error = errno;
    if (!error && rename(temporary.c_str(), path.c_str()) != 0)
        error = errno;
    if (error)
        (void)unlink(temporary.c_str());
    return error;
}

// Copies the system disk from the packaged rawfile into filesDir once.
// The read-only image cannot be opened through the UML kernel directly from a
// rawfile descriptor, so the first start materializes it as a regular file.
int ProvisionSystemDisk(const std::string &files, int source, std::uint64_t offset,
    std::uint64_t length, const std::string &expectedDigest)
{
    g_provisionTotal.store(0);
    g_provisionDone.store(0);
    g_provisionTotal.store(length);
    const std::string target = files + "/" + SystemDiskName;
    const std::string digestPath = files + "/" + SystemDigestName;
    struct stat status{};
    if (!expectedDigest.empty() && lstat(target.c_str(), &status) == 0 && S_ISREG(status.st_mode) &&
        ReadDigestMarker(digestPath) == expectedDigest) {
        g_provisionDone.store(length);
        return 0;
    }
    const std::string temporary = target + ".tmp";
    const int out = open(temporary.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (out < 0)
        return errno;
    std::vector<unsigned char> buffer(1U << 20);
    std::uint64_t done = 0;
    int error = 0;
    while (done < length && !error) {
        const auto want = static_cast<std::size_t>(
            std::min<std::uint64_t>(buffer.size(), length - done));
        ssize_t got;
        do {
            got = pread(source, buffer.data(), want, static_cast<off_t>(offset + done));
        } while (got < 0 && errno == EINTR);
        if (got <= 0) {
            error = got < 0 ? errno : EIO;
            break;
        }
        std::size_t written = 0;
        while (written < static_cast<std::size_t>(got)) {
            ssize_t put;
            do {
                put = pwrite(out, buffer.data() + written,
                    static_cast<std::size_t>(got) - written,
                    static_cast<off_t>(done + written));
            } while (put < 0 && errno == EINTR);
            if (put <= 0) {
                error = put < 0 ? errno : EIO;
                break;
            }
            written += static_cast<std::size_t>(put);
        }
        done += static_cast<std::uint64_t>(got);
        g_provisionDone.store(done);
    }
    if (!error && fsync(out) != 0)
        error = errno;
    if (!error && fchmod(out, S_IRUSR) != 0)
        error = errno;
    if (close(out) != 0 && !error)
        error = errno;
    if (!error && rename(temporary.c_str(), target.c_str()) != 0)
        error = errno;
    if (error)
        (void)unlink(temporary.c_str());
    if (!error && !expectedDigest.empty())
        error = WriteDigestMarker(digestPath, expectedDigest);
    return error;
}

[[clang::no_destroy]] NativeFrontend frontend;

// start(cacheDir, filesDir, initramfsFd, initramfsOffset, initramfsLength,
//       dataSeedFd, dataSeedOffset, dataSeedLength,
//       cmdlineFd, cmdlineOffset, cmdlineLength,
//       width, height, cpuCount, memoryBytes, dataBytes, bluetooth, camera, microphone, dpi, bootEdges)
napi_value Start(napi_env env, napi_callback_info info)
{
    constexpr std::size_t argc = 21;
    napi_value argv[argc]{};
    std::string cache, files;
    int initramfsFd = -1, seedFd = -1, cmdlineFd = -1;
    std::uint64_t initramfsOffset = 0, initramfsLength = 0;
    std::uint64_t seedOffset = 0, seedLength = 0;
    std::uint64_t cmdlineOffset = 0, cmdlineLength = 0;
    int32_t width = 0, height = 0;
    int32_t dpi = 0;
    int32_t cpuCount = 0;
    int64_t memory = 0;
    int64_t dataBytes = 0;
    bool bluetooth = false;
    bool camera = false;
    bool microphone = false;
    constexpr std::size_t edgesLimit = 70;
    char bootEdges[edgesLimit + 1]{};
    std::size_t edgesLength = 0;
    std::size_t count = argc;
    if (napi_get_cb_info(env, info, &count, argv, nullptr, nullptr) != napi_ok ||
        count != argc ||
        !GetPath(env, argv[0], cache) || !GetPath(env, argv[1], files) ||
        !GetMedia(env, argv + 2, initramfsFd, initramfsOffset, initramfsLength) ||
        !GetMedia(env, argv + 5, seedFd, seedOffset, seedLength) ||
        !GetMedia(env, argv + 8, cmdlineFd, cmdlineOffset, cmdlineLength) ||
        napi_get_value_int32(env, argv[11], &width) != napi_ok ||
        napi_get_value_int32(env, argv[12], &height) != napi_ok ||
        napi_get_value_int32(env, argv[13], &cpuCount) != napi_ok ||
        napi_get_value_int64(env, argv[14], &memory) != napi_ok ||
        napi_get_value_int64(env, argv[15], &dataBytes) != napi_ok ||
        napi_get_value_bool(env, argv[16], &bluetooth) != napi_ok ||
        napi_get_value_bool(env, argv[17], &camera) != napi_ok ||
        napi_get_value_bool(env, argv[18], &microphone) != napi_ok ||
        napi_get_value_int32(env, argv[19], &dpi) != napi_ok ||
        napi_get_value_string_utf8(env, argv[20], nullptr, 0, &edgesLength) != napi_ok ||
        edgesLength > edgesLimit ||
        napi_get_value_string_utf8(env, argv[20], bootEdges, sizeof(bootEdges), &edgesLength) != napi_ok)
        return Number(env, -EINVAL);
    if (std::strpbrk(files.c_str(), ",: \t\n\r") ||
        width < 1 || height < 1 || width > 4096 || height > 4096 || dpi <= 0 ||
        cpuCount < 1 || cpuCount > static_cast<std::int32_t>(UML_OHOS_MAX_CPUS) ||
        memory < static_cast<std::int64_t>(GuestMemoryMin) ||
        memory > static_cast<std::int64_t>(GuestMemoryMax) ||
        dataBytes < static_cast<std::int64_t>(DataDiskMinBytes) ||
        dataBytes > static_cast<std::int64_t>(DataDiskMaxBytes) ||
        dataBytes % static_cast<std::int64_t>(DataDiskStepBytes) != 0)
        return Number(env, -EINVAL);
    // The launch parameters env.OHDROID_CPUS and env.OHDROID_MEMORY_GIB replace
    // the app's vCPU count and guest memory (in GiB) for a diagnostic launch;
    // a value the product would reject is ignored.
    if (const char *text = std::getenv("OHDROID_CPUS")) {
        char *end = nullptr;
        const long value = std::strtol(text, &end, 10);
        if (*text && !*end && value >= 1 && value <= UML_OHOS_MAX_CPUS)
            cpuCount = static_cast<std::int32_t>(value);
    }
    if (const char *text = std::getenv("OHDROID_MEMORY_GIB")) {
        char *end = nullptr;
        const long value = std::strtol(text, &end, 10);
        constexpr std::int64_t gib = 1LL << 30;
        const std::int64_t bytes = value > 0 && value <= static_cast<long>(GuestMemoryMax / gib) ?
            static_cast<std::int64_t>(value) * gib : 0;
        if (*text && !*end && bytes >= static_cast<std::int64_t>(GuestMemoryMin))
            memory = bytes;
    }

    std::string command;
    if (const int error = ReadCommand(cmdlineFd, cmdlineOffset, cmdlineLength, command))
        return Number(env, -error);
    // The launch parameter env.OHDROID_ADB=1 opens the debugging channel: the
    // guest's adbd listens on TCP 5555 without the authorization prompt, and
    // the user-mode network forwards the host's loopback TCP 5555 to it, so
    // `hdc fport tcp:5555 tcp:5555` and `adb connect 127.0.0.1:5555` reach
    // getevent, logcat and dumpsys in the guest. A product launch keeps the
    // vsock-only adbd.
    const char *adbSwitch = std::getenv("OHDROID_ADB");
    const bool adbForward = adbSwitch != nullptr && *adbSwitch != '\0';
    std::vector<std::string> guestArguments;
    if (const int error = BuildAndroidArguments(command, adbForward, bluetooth, dpi,
            std::string_view(bootEdges, edgesLength), guestArguments))
        return Number(env, -error);
    std::vector<const char *> argumentPointers;
    argumentPointers.reserve(guestArguments.size());
    for (const auto &argument : guestArguments)
        argumentPointers.push_back(argument.c_str());

    const std::string systemDisk = files + "/" + SystemDiskName;
    if (const int error = PrepareSystemDisk(systemDisk))
        return Number(env, -error);

    // The camera switch is read once, when the guest starts: the worker's
    // camera device captures only for a live start and publishes black frames
    // and a lens cover for a blocked one.
    return Number(env, frontend.Start(cache, true,
        static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height),
        static_cast<std::uint32_t>(cpuCount),
        [&](const FrontendChannels &channels, int &console, int &control) {
            setenv("OHDROID_CAMERA", camera ? "live" : "blocked", 1);
            setenv("UML_OHOS_MICROPHONE", microphone ? "live" : "blocked", 1);
            auto request = channels.Request();
            request.disk_directory = files.c_str();
            request.disk_name = DataDiskName;
            request.disk_size = static_cast<std::uint64_t>(dataBytes);
            request.disk_seed = {seedFd, seedOffset, seedLength};
            auto &args = request.session;
            args.initramfs_fd = initramfsFd;
            args.initramfs_offset = initramfsOffset;
            args.initramfs_length = initramfsLength;
            args.readonly_disk_path = systemDisk.c_str();
#if __has_include("aot-release.h")
            if (ReadDigestMarker(files + "/" + SystemDigestName) == AotSystemDiskSha256)
                args.aot_release = AotRelease;
#endif
            args.enable_network = 1;
            args.enable_vsock = 1;
            args.guest_memory_bytes = static_cast<std::uint64_t>(memory);
            args.hvc_console = 1;
            args.guest_arg_count = static_cast<std::uint32_t>(argumentPointers.size());
            args.guest_args = argumentPointers.data();
            if (adbForward) {
                args.host_forward_count = 1;
                std::snprintf(args.host_forwards[0], sizeof(args.host_forwards[0]), "tcp:5555-5555");
            }
            return LaunchWorkerThread(request, console, control);
        }));
}

napi_value GetCameraState(napi_env env, napi_callback_info)
{
    void *worker = dlopen("libuml_shell_worker.so", RTLD_NOW | RTLD_NOLOAD);
    if (worker == nullptr)
        return Number(env, UML_WORKER_CAMERA_IDLE);
    const auto state = reinterpret_cast<decltype(&UmlWorkerGetCameraState)>(
        dlsym(worker, "UmlWorkerGetCameraState"));
    const int result = state != nullptr ? state() : UML_WORKER_CAMERA_IDLE;
    dlclose(worker);
    return Number(env, result);
}

struct ProvisionWork {
    napi_async_work work{};
    napi_deferred deferred{};
    std::string files;
    std::string digest;
    int source{-1};
    std::uint64_t offset{};
    std::uint64_t length{};
    int result{-EIO};
};

void RunProvision(napi_env, void *data)
{
    auto *work = static_cast<ProvisionWork *>(data);
    work->result = -ProvisionSystemDisk(work->files, work->source, work->offset, work->length,
        work->digest);
}

void CompleteProvision(napi_env env, napi_status status, void *data)
{
    std::unique_ptr<ProvisionWork> work(static_cast<ProvisionWork *>(data));
    if (work->source >= 0)
        close(work->source);
    napi_value value{};
    const int result = status == napi_ok ? work->result : -ECANCELED;
    if (napi_create_int32(env, result, &value) == napi_ok)
        napi_resolve_deferred(env, work->deferred, value);
    napi_delete_async_work(env, work->work);
}

// provisionSystem(filesDir, fd, offset, length, digest). The copy runs on the
// NAPI worker pool so the 1 GiB system image does not block the UI thread.
// The digest is the packaged image's SHA-256, read from the rawfile beside it.
napi_value ProvisionSystem(napi_env env, napi_callback_info info)
{
    constexpr std::size_t argc = 5;
    napi_value argv[argc]{};
    std::string files;
    int32_t source = -1;
    int64_t offset = -1, length = 0;
    char digestText[65] = {};
    std::size_t digestLength = 0;
    std::size_t count = argc;
    napi_deferred deferred = nullptr;
    napi_value promise = nullptr;
    if (napi_create_promise(env, &deferred, &promise) != napi_ok)
        return nullptr;
    if (napi_get_cb_info(env, info, &count, argv, nullptr, nullptr) != napi_ok ||
        count != argc || !GetPath(env, argv[0], files) ||
        napi_get_value_int32(env, argv[1], &source) != napi_ok || source < 0 ||
        napi_get_value_int64(env, argv[2], &offset) != napi_ok || offset < 0 ||
        napi_get_value_int64(env, argv[3], &length) != napi_ok || length <= 0 ||
        napi_get_value_string_utf8(env, argv[4], digestText, sizeof(digestText), &digestLength) !=
            napi_ok || digestLength == 0) {
        napi_value value{};
        napi_create_int32(env, -EINVAL, &value);
        napi_resolve_deferred(env, deferred, value);
        return promise;
    }
    const int duplicate = fcntl(source, F_DUPFD_CLOEXEC, 3);
    if (duplicate < 0) {
        napi_value value{};
        napi_create_int32(env, -errno, &value);
        napi_resolve_deferred(env, deferred, value);
        return promise;
    }
    auto work = std::unique_ptr<ProvisionWork>(new (std::nothrow) ProvisionWork);
    if (!work) {
        close(duplicate);
        napi_value value{};
        napi_create_int32(env, -ENOMEM, &value);
        napi_resolve_deferred(env, deferred, value);
        return promise;
    }
    work->deferred = deferred;
    work->files = std::move(files);
    work->digest = digestText;
    work->source = duplicate;
    work->offset = static_cast<std::uint64_t>(offset);
    work->length = static_cast<std::uint64_t>(length);
    napi_value name{};
    if (napi_create_string_utf8(env, "ProvisionSystem", NAPI_AUTO_LENGTH, &name) != napi_ok ||
        napi_create_async_work(env, nullptr, name, RunProvision, CompleteProvision,
            work.get(), &work->work) != napi_ok ||
        napi_queue_async_work(env, work->work) != napi_ok) {
        if (work->work)
            napi_delete_async_work(env, work->work);
        close(duplicate);
        napi_value value{};
        napi_create_int32(env, -EIO, &value);
        napi_resolve_deferred(env, deferred, value);
        return promise;
    }
    work.release();
    return promise;
}

// setenv(name, value). The renderer and the worker read their diagnostics
// (VIRGL_LOG_LEVEL, VREND_DEBUG) from the process environment, so a launch
// parameter can switch them on without a rebuilt package.
napi_value SetEnv(napi_env env, napi_callback_info info)
{
    constexpr std::size_t argc = 2;
    napi_value argv[argc]{};
    std::string name, value;
    std::size_t count = argc;
    if (napi_get_cb_info(env, info, &count, argv, nullptr, nullptr) != napi_ok || count != argc)
        return Number(env, -EINVAL);
    size_t length = 0;
    if (napi_get_value_string_utf8(env, argv[0], nullptr, 0, &length) != napi_ok || !length)
        return Number(env, -EINVAL);
    name.resize(length + 1);
    if (napi_get_value_string_utf8(env, argv[0], name.data(), name.size(), &length) != napi_ok)
        return Number(env, -EINVAL);
    name.resize(length);
    // getenv's name has no '=' and is not empty.
    if (name.find('=') != std::string::npos)
        return Number(env, -EINVAL);
    if (napi_get_value_string_utf8(env, argv[1], nullptr, 0, &length) != napi_ok)
        return Number(env, -EINVAL);
    value.resize(length + 1);
    if (napi_get_value_string_utf8(env, argv[1], value.data(), value.size(), &length) != napi_ok)
        return Number(env, -EINVAL);
    value.resize(length);
    return Number(env, setenv(name.c_str(), value.c_str(), 1) == 0 ? 0 : errno);
}

// getenvNumber(name): a numeric launch-parameter override, 0 when unset.
// Pointer calibration needs a quick A/B without rebuilding the package.
napi_value GetEnvNumber(napi_env env, napi_callback_info info)
{
    constexpr std::size_t argc = 1;
    napi_value argv[argc]{};
    std::size_t count = argc;
    if (napi_get_cb_info(env, info, &count, argv, nullptr, nullptr) != napi_ok || count != argc)
        return Number(env, 0);
    size_t length = 0;
    if (napi_get_value_string_utf8(env, argv[0], nullptr, 0, &length) != napi_ok || !length)
        return Number(env, 0);
    std::string name(length + 1, '\0');
    if (napi_get_value_string_utf8(env, argv[0], name.data(), name.size(), &length) != napi_ok)
        return Number(env, 0);
    name.resize(length);
    const char *raw = std::getenv(name.c_str());
    if (raw == nullptr || *raw == '\0')
        return Number(env, 0);
    char *end = nullptr;
    const double value = std::strtod(raw, &end);
    return Number(env, end != raw && std::isfinite(value) ? value : 0);
}

// provisionProgress() reports the copy's write-back as 0..1, or -1 before a
// copy has been requested.
napi_value ProvisionProgress(napi_env env, napi_callback_info)
{
    const std::uint64_t total = g_provisionTotal.load();
    if (total == 0)
        return Number(env, -1);
    napi_value value{};
    if (napi_create_double(env,
            static_cast<double>(g_provisionDone.load()) / static_cast<double>(total), &value) != napi_ok)
        return Number(env, -EIO);
    return value;
}

napi_value Init(napi_env env, napi_value exports)
{
    frontend.Export(env, exports, true);
    RegisterAdb(env, exports);
    RegisterAdbBridge(env, exports);
    RegisterHaptics(env, exports);
    RegisterGnss(env, exports);
    RegisterMotion(env, exports);
    RegisterBluetooth(env, exports);
    RegisterGamepad(env, exports);
    const napi_property_descriptor descriptors[] = {
        {"start", nullptr, Start, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"getCameraState", nullptr, GetCameraState, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"provisionSystem", nullptr, ProvisionSystem, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"provisionProgress", nullptr, ProvisionProgress, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"setenv", nullptr, SetEnv, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"getenvNumber", nullptr, GetEnvNumber, nullptr, nullptr, nullptr, napi_default, nullptr},
    };
    napi_define_properties(env, exports,
        sizeof(descriptors) / sizeof(descriptors[0]), descriptors);
    return exports;
}

napi_module module = {1, 0, nullptr, Init, "ohdroid_terminal", nullptr, {0}};

} // namespace

extern "C" __attribute__((constructor)) void RegisterOhdroidTerminal()
{
    napi_module_register(&module);
}

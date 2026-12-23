// SPDX-License-Identifier: GPL-2.0-or-later
#include "native_frontend.hpp"
#include "disk_image.hpp"

#include <cerrno>
#include <cstring>
#include <iterator>
#include <new>
#include <string>
#include <sys/stat.h>
#include <vector>

namespace {

constexpr const char *DiskName = "ulix-debian.img";
constexpr std::uint64_t DiskSize = std::uint64_t{ULIX_DISK_SIZE_MIB} << 20;
constexpr std::uint64_t LegacyDiskSize = 4ULL << 30;
constexpr std::uint64_t GuestMemoryMin = 512ULL << 20;
constexpr std::uint64_t GuestMemoryMax = 16ULL << 30;
// The disk's first GPT partition is the root filesystem. The kernel mounts it
// directly; no initramfs is copied into the session.
constexpr const char *const GuestArgs[] = {
    "ip=dhcp", "root=/dev/ubda1", "rootfstype=ext4", "init=/sbin/init", "rw"};

bool GetHostForwards(napi_env env, napi_value value, std::vector<std::string> &specs)
{
    bool array = false;
    uint32_t length = 0;
    if (napi_is_array(env, value, &array) != napi_ok || !array ||
        napi_get_array_length(env, value, &length) != napi_ok ||
        length > UML_OHOS_MAX_HOST_FORWARDS)
        return false;
    specs.reserve(length);
    for (uint32_t index = 0; index < length; ++index) {
        napi_value item{};
        napi_valuetype type{};
        size_t size = 0;
        if (napi_get_element(env, value, index, &item) != napi_ok ||
            napi_typeof(env, item, &type) != napi_ok || type != napi_string ||
            napi_get_value_string_utf8(env, item, nullptr, 0, &size) != napi_ok ||
            size == 0 || size >= UML_OHOS_MAX_HOST_FORWARD_BYTES)
            return false;
        std::string spec(size + 1, '\0');
        if (napi_get_value_string_utf8(env, item, spec.data(), spec.size(), &size) != napi_ok)
            return false;
        spec.resize(size);
        specs.push_back(std::move(spec));
    }
    return true;
}

[[clang::no_destroy]] NativeFrontend frontend({"ULIX_GUEST_READY", {
    "ULIX_XFCE_STARTING", "ULIX_XFCE_READY", "ULIX_XFCE_START_FAILED", "ULIX_XFCE_ENDED",
}});

// start(cacheDir, filesDir, seedFd, seedOffset, seedLength, width, height,
//       cpuCount, memoryBytes, forwards, downloadFd, dpi)
napi_value Start(napi_env env, napi_callback_info info)
{
    size_t argc = 12;
    napi_value argv[12]{};
    std::string cache, files;
    std::vector<std::string> forwards;
    ShellMedia seed;
    int32_t width = 0, height = 0, cpuCount = 0, download = -1, dpi = 0;
    std::int64_t memory = 0;
    if (napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr) != napi_ok || argc != 12 ||
        !GetPath(env, argv[0], cache) || !GetPath(env, argv[1], files) ||
        !GetMedia(env, argv + 2, seed) ||
        napi_get_value_int32(env, argv[5], &width) != napi_ok ||
        napi_get_value_int32(env, argv[6], &height) != napi_ok ||
        napi_get_value_int32(env, argv[7], &cpuCount) != napi_ok ||
        napi_get_value_int64(env, argv[8], &memory) != napi_ok ||
        napi_get_value_int32(env, argv[10], &download) != napi_ok || download < -1 ||
        napi_get_value_int32(env, argv[11], &dpi) != napi_ok || dpi < 48 || dpi > 960 ||
        width < 0 || height < 0 || width > 4096 || height > 4096 ||
        cpuCount < 1 || cpuCount > static_cast<std::int32_t>(UML_OHOS_MAX_CPUS) ||
        memory < static_cast<std::int64_t>(GuestMemoryMin) ||
        memory > static_cast<std::int64_t>(GuestMemoryMax) ||
        !GetHostForwards(env, argv[9], forwards))
        return Number(env, -EINVAL);
    if (download >= 0) {
        struct stat status{};
        if (fstat(download, &status) != 0)
            return Number(env, -errno);
        if (!S_ISDIR(status.st_mode))
            return Number(env, -ENOTDIR);
    }
    // The guest reads the desktop DPI from its command line (ulix.dpi=N) and
    // ulix-desktop applies it to the Xfce channels before xfconfd starts.
    std::vector<std::string> guestArgs(std::begin(GuestArgs), std::end(GuestArgs));
    guestArgs.emplace_back("ulix.dpi=" + std::to_string(dpi));
    std::vector<const char *> guestArgv;
    guestArgv.reserve(guestArgs.size());
    for (const auto &argument : guestArgs)
        guestArgv.push_back(argument.c_str());

    return Number(env, frontend.Start(cache, true, static_cast<std::uint32_t>(width),
        static_cast<std::uint32_t>(height), static_cast<std::uint32_t>(cpuCount),
        [&](const FrontendChannels &channels, int &console, int &control) {
            auto request = channels.Request();
            request.disk_directory = files.c_str();
            request.disk_name = DiskName;
            request.disk_size = DiskSize;
            request.legacy_disk_size = LegacyDiskSize;
            request.grow_filesystem_arg = "systemd.wants=systemd-growfs-root.service";
            request.disk_seed = seed;
            auto &args = request.session;
            // The session ABI carries optional initramfs media; the kernel
            // mounts the disk root directly, so they stay empty.
            args.initramfs_fd = -1;
            args.initramfs_offset = 0;
            args.initramfs_length = 0;
            args.guest_memory_bytes = static_cast<std::uint64_t>(memory);
            args.enable_network = 1;
            args.enable_vsock = 1;
            args.guest_args = guestArgv.data();
            args.guest_arg_count = static_cast<std::uint32_t>(guestArgv.size());
            // The granted Download directory is hostfs slot 0; the guest's
            // fstab mounts it over the user's Download folder.
            args.share_fds[0] = download;
            args.host_forward_count = static_cast<std::uint32_t>(forwards.size());
            for (std::size_t index = 0; index < forwards.size(); ++index)
                std::memcpy(args.host_forwards[index], forwards[index].c_str(),
                    forwards[index].size() + 1);
            return LaunchWorkerThread(request, console, control);
        }));
}

napi_value ResetDisk(napi_env env, napi_callback_info info)
{
    size_t argc = 1;
    napi_value argument{};
    try {
        std::string directory;
        if (napi_get_cb_info(env, info, &argc, &argument, nullptr, nullptr) != napi_ok || argc != 1 ||
            !GetPath(env, argument, directory))
            return Number(env, -EINVAL);
        DiskImage disk;
        return Number(env, -disk.Reset(directory.c_str(), DiskName));
    } catch (const std::bad_alloc &) {
        return Number(env, -ENOMEM);
    }
}

napi_value Init(napi_env env, napi_value exports)
{
    // No console controls: the desktop service is started by systemd in the
    // guest, so the host never writes to the guest console.
    frontend.Export(env, exports, false);
    const napi_property_descriptor properties[] = {
        {"start", nullptr, Start, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"resetDisk", nullptr, ResetDisk, nullptr, nullptr, nullptr, napi_default, nullptr},
    };
    napi_define_properties(env, exports, std::size(properties), properties);
    ExportDesktopIme(env, exports);
    return exports;
}

napi_module module = {1, 0, nullptr, Init, "ulix_terminal", nullptr, {0}};

} // namespace

extern "C" __attribute__((constructor)) void RegisterUlixTerminal()
{
    napi_module_register(&module);
}

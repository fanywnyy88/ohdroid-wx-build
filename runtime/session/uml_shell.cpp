// SPDX-License-Identifier: GPL-2.0-or-later
#include "uml_shell.h"

#include "boot_disks.hpp"
#include "carrier_signals.h"
#ifdef UML_OHOS_DISK_EIO_PROBE
#include "disk_fault.hpp"
#endif
#if DARWIN_UML_X86_64_USERSPACE_ONLY
#include <asm/hwcap.h>
#include <sys/auxv.h>
#else
#include "a64_host.h"
#if UML_AOT
#include "cpu/arm64/aot/aot_runtime.hpp"
#endif
#ifdef UML_OHOS_A64_JIT
#include "cpu/arm64/jit/jit_cache_geometry.hpp"
#endif
#endif
#include "elf_image.h"
#include "initramfs_source.hpp"
#include "memory_bridge.h"
#include "runtime/native_kernel_layout.hpp"
#include "session_state.h"
#ifdef UML_OHOS_VIRTIO_VSOCK
#include "session_relay.h"
#endif
#include "uml_darwin_cpu.h"
#include "uml_darwin_host.h"
#include "uml_darwin_memory.h"
#include <hilog/log.h>
// The worker thread's progress marker (session_state.cpp); the exit report
// prints it so an error names the step that returned it.
extern "C" void uml_ohos_set_worker_stage(const char *stage) noexcept;
extern "C" const char *uml_ohos_worker_stage(void) noexcept;
#ifdef UML_OHOS_X86_ACCOUNTING
#include "cpu/x86_64/code_page_registry.hpp"
#include "memory/mmu/frame_accounting.hpp"
#include <hilog/log.h>
#endif
#if defined(UML_OHOS_VIRTIO_POC) || defined(UML_OHOS_GPU_2D) || defined(UML_OHOS_VIRTIO_AUDIO) || \
    defined(UML_OHOS_VIRTIO_GNSS) || defined(UML_OHOS_VIRTIO_CAMERA)
#include "virtio/backend.hpp"
#include "vhost_user_device.hpp"
#endif
#ifdef UML_OHOS_VIRTIO_AUDIO
#include "virtio/audio.hpp"
#endif
#ifdef UML_OHOS_GPU_2D
#include "virtio/gpu_2d.hpp"
#ifdef UML_OHOS_GPU_NATIVE_BUFFER_PROBE
#include "virtio/gpu_native_buffer_probe.hpp"
#endif
#ifdef UML_OHOS_VIRTIO_VIRGL
#include "virtio/gpu_virgl.hpp"
#endif
#endif
#ifdef UML_OHOS_VIRTIO_INPUT
#include "virtio/input.hpp"
#endif
#ifdef UML_OHOS_VIRTIO_VSOCK
#include "virtio/vsock.hpp"
#endif
#ifdef UML_OHOS_VIRTIO_GNSS
#include "virtio/gnss.hpp"
#endif
#ifdef UML_OHOS_VIRTIO_BATTERY
#include "virtio/battery.hpp"
#endif
#ifdef UML_OHOS_VIRTIO_CAMERA
#include "virtio/camera.hpp"
#endif
#ifdef UML_OHOS_NETWORK_BACKEND
#include <hilog/log.h>
#include "uml_darwin_network.h"
#include "uml_slirp_net.h"
#endif

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <fcntl.h>
#include <functional>
#include <new>
#include <poll.h>
#include <signal.h>
#include <ucontext.h>
#include <string>
#include <string_view>
#include <vector>
#include <sys/eventfd.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <system_error>
#include <thread>
#include <unistd.h>

namespace {

constexpr auto ShellLayout = uml::runtime::DeviceNativeKernelGeometry::derive_at(
    512UL << 20, DARWIN_UML_NATIVE_ADDRESS_START);
constexpr auto DesktopLayout = uml::runtime::DeviceNativeKernelGeometry::derive_at(
    1024UL << 20, DARWIN_UML_NATIVE_ADDRESS_START);
static_assert(ShellLayout.valid && DesktopLayout.valid);
static_assert(ShellLayout.window_end == 0xca000b000UL && DesktopLayout.window_end == 0xcc000b000UL);
/* Guest RAM is chosen by the product for each session. The kernel window is
 * derived for the requested size; the geometry's own validity decides
 * whether the size fits the native envelope. */
constexpr std::uint64_t GuestMemoryGranularity = 1UL << 20;

struct KernelCrashCapture {
    char path[256];
    volatile sig_atomic_t active{};
};
KernelCrashCapture kernelCrashCapture;

void crash_write(int fd, const char *text)
{
    size_t length = 0;
    while (text[length] != '\0')
        ++length;
    size_t offset = 0;
    while (offset < length) {
        const ssize_t written = write(fd, text + offset, length - offset);
        if (written <= 0)
            break;
        offset += static_cast<size_t>(written);
    }
}

void crash_hex(int fd, uintptr_t value)
{
    static const char digits[] = "0123456789abcdef";
    char buffer[2 * sizeof(uintptr_t)];
    size_t index = sizeof(buffer);
    do {
        buffer[--index] = digits[value & 15U];
        value >>= 4;
    } while (value != 0);
    size_t offset = index;
    while (offset < sizeof(buffer)) {
        const ssize_t written = write(fd, buffer + offset, sizeof(buffer) - offset);
        if (written <= 0)
            break;
        offset += static_cast<size_t>(written);
    }
}

void kernel_crash_handler(int number, siginfo_t *info, void *context)
{
    if (kernelCrashCapture.active == 0)
        _exit(128 + number);
    kernelCrashCapture.active = 0;
    const int fd = open(kernelCrashCapture.path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd >= 0) {
        crash_write(fd, "signal=0x");
        crash_hex(fd, static_cast<uintptr_t>(number));
        crash_write(fd, "\naddr=0x");
        crash_hex(fd, info != nullptr ? reinterpret_cast<uintptr_t>(info->si_addr) : 0U);
        uintptr_t pc = 0;
        if (context != nullptr) {
            const auto *ucontext = static_cast<const ucontext_t *>(context);
            pc = static_cast<uintptr_t>(ucontext->uc_mcontext.pc);
        }
        crash_write(fd, "\npc=0x");
        crash_hex(fd, pc);
        crash_write(fd, "\nstage=");
        crash_write(fd, uml_ohos_worker_stage());
        crash_write(fd, "\n");
        close(fd);
    }
    _exit(128 + number);
}

#ifdef UML_OHOS_VIRTIO_VSOCK
struct ControlRelay {
    uml_session_relay relay{};
    ~ControlRelay() { uml_session_relay_stop(&relay); }
};

int connect_vsock_with_retry(uint32_t port, uint32_t timeout_ms, int cancel_fd)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    for (;;) {
        pollfd cancel{cancel_fd, POLLRDHUP, 0};
        if (poll(&cancel, 1, 0) > 0)
            return -ECANCELED;
        const auto remaining = deadline - std::chrono::steady_clock::now();
        if (remaining <= std::chrono::milliseconds::zero())
            return -ETIMEDOUT;
        const int fd = uml_ohos_shell_connect_vsock(port,
            static_cast<uint32_t>(std::clamp<std::int64_t>(
                std::chrono::duration_cast<std::chrono::milliseconds>(remaining).count(), 1, 250)));
        OH_LOG_Print(LOG_APP, LOG_INFO, 0, "UMLCtl", "vsock connect port=%{public}u result=%{public}d",
            port, fd);
        if (fd >= 0)
            return fd;
        switch (-fd) {
        case ECONNREFUSED:
        case ETIMEDOUT:
        case EINTR:
        case EPIPE:
        case ECONNRESET:
        case EAGAIN:
        /* The guest's virtio-vsock device probes after the relay starts, so
         * the first connect can precede the device and report ENODEV. Treat
         * it as the same boot-window condition as a refused port. */
        case ENODEV:
            break;
        default:
            return fd;
        }
        if (poll(&cancel, 1, 100) > 0)
            return -ECANCELED;
    }
}
#endif

int copy_guest_arguments(const uml_ohos_shell_args &args, std::vector<std::string> &parameters)
{
    constexpr std::string_view reserved[] = {
        "mem", "console", "initrd", "con", "con0", "ncpus", "uml_dir", "hostfs_fds",
    };
    if (args.guest_arg_count > UML_OHOS_MAX_GUEST_ARGS ||
        (args.guest_arg_count && !args.guest_args))
        return EINVAL;
    std::size_t bytes = 0;
    parameters.reserve(args.guest_arg_count);
    for (uint32_t i = 0; i < args.guest_arg_count; ++i) {
        const char *text = args.guest_args[i];
        if (!text)
            return EINVAL;
        const std::string_view argument(text, strnlen(text, UML_OHOS_MAX_GUEST_ARG_BYTES));
        const auto key = argument.substr(0, argument.find('='));
        bytes += argument.size() + 1;
        if (key.empty() || argument.size() == UML_OHOS_MAX_GUEST_ARG_BYTES ||
            bytes > 2048 || argument.find_first_of(" \t\n\r\"") != std::string_view::npos ||
            std::find(std::begin(reserved), std::end(reserved), key) != std::end(reserved) ||
            key.starts_with("ubd") || key.starts_with("virtio_uml.") ||
            (key.starts_with("con") && key.size() > 3 && key[3] >= '0' && key[3] <= '9'))
            return EINVAL;
        parameters.emplace_back(argument);
    }
    return 0;
}

struct Import {
    const char *name;
    std::uintptr_t address;
};

const Import Imports[] = {
#include "uml_shell_imports.inc"
};

#ifdef UML_OHOS_DISK_EIO_PROBE
uml::ohos::DiskWriteFault diskFault;

ssize_t ProbeDiskWrite(int fd, const void *data, std::size_t size, off_t offset)
{
    return diskFault.Write(fd, data, size, offset);
}
#endif

struct Resolver {
    void *libc{dlopen("libc.so", RTLD_NOW | RTLD_LOCAL)};
    bool seen[std::size(Imports)]{};
    unsigned int count{};
    bool probeDiskWrite{};

    ~Resolver()
    {
        if (libc)
            dlclose(libc);
    }
};

int resolve(void *context, const char *name, std::uintptr_t *address)
{
    auto &resolver = *static_cast<Resolver *>(context);
    const auto *found = std::find_if(std::begin(Imports), std::end(Imports), [name](const Import &item) {
        return std::strcmp(item.name, name) == 0;
    });
    if (found == std::end(Imports))
        return ENOENT;
    *address = found->address ? found->address : reinterpret_cast<std::uintptr_t>(dlsym(resolver.libc, name));
#ifdef UML_OHOS_DISK_EIO_PROBE
    if (resolver.probeDiskWrite && std::strcmp(name, "pwrite") == 0)
        *address = reinterpret_cast<std::uintptr_t>(&ProbeDiskWrite);
#endif
    if (!*address)
        return ENOENT;
    auto &seen = resolver.seen[found - std::begin(Imports)];
    if (!seen) {
        ++resolver.count;
        seen = true;
    }
    return 0;
}

void *map_kernel_window(uintptr_t start, size_t length)
{
    void *base = MAP_FAILED;
#ifdef MAP_FIXED_NOREPLACE
    base = mmap(reinterpret_cast<void *>(start), length, PROT_NONE,
        MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE, -1, 0);
#endif
    if (base == MAP_FAILED)
        base = mmap(reinterpret_cast<void *>(start), length, PROT_NONE,
            MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    return base;
}

struct Window {
    explicit Window(const uml::runtime::NativeKernelLayout &layout)
        : length(layout.window_end - layout.window_start),
          base(map_kernel_window(layout.window_start, length)) {}

    std::size_t length;
    void *base;
    bool admitted{};

    ~Window()
    {
        if (admitted)
            uml_ohos_memory_end();
        if (base != MAP_FAILED)
            munmap(base, length);
    }
};

struct Initramfs {
    std::string path;
    int fd{-1};

    ~Initramfs()
    {
        if (fd >= 0) {
            close(fd);
            unlink(path.c_str());
        }
    }

    bool provided() const { return fd >= 0; }

    int copy_from(const uml_ohos_shell_args &args)
    {
        if (const int error = uml::ohos::check_initramfs_descriptor(args.initramfs_fd,
                args.initramfs_offset, args.initramfs_length))
            return error;
        if (args.initramfs_fd == -1)
            return 0;
        struct stat backing{};
        if (fstat(args.initramfs_fd, &backing) < 0)
            return errno;
        if (const int error = uml::ohos::check_initramfs_backing(args.initramfs_fd,
                args.initramfs_offset, args.initramfs_length, S_ISREG(backing.st_mode),
                backing.st_size > 0 ? static_cast<std::uint64_t>(backing.st_size) : 0))
            return error;

        path = std::string(args.cache_dir) + "/uml-initramfs-XXXXXX";
        fd = mkstemp(path.data());
        if (fd < 0)
            return errno;
        char buffer[32768];
        std::uint64_t copied = 0;
        while (copied < args.initramfs_length) {
            const auto wanted = std::min<std::uint64_t>(sizeof(buffer), args.initramfs_length - copied);
            const auto offset = static_cast<off_t>(args.initramfs_offset + copied);
            const auto read_count = pread(args.initramfs_fd, buffer, wanted, offset);
            if (read_count < 0 && errno == EINTR)
                continue;
            if (read_count <= 0)
                return read_count < 0 ? errno : EIO;
            ssize_t written = 0;
            while (written < read_count) {
                const auto count = write(fd, buffer + written, read_count - written);
                if (count < 0 && errno == EINTR)
                    continue;
                if (count <= 0)
                    return count < 0 ? errno : EIO;
                written += count;
            }
            copied += read_count;
        }
        return 0;
    }
};

struct StopDescriptor {
    int fd{eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK)};

    ~StopDescriptor()
    {
        if (fd >= 0)
            close(fd);
    }
};

#if UML_AOT
struct AotSession {
    explicit AotSession(const uml_ohos_aot_release &identity)
    {
        namespace aot = uml::cpu::arm64::aot;
        uml::cpu::AotRelease release{};
        const auto length = strnlen(identity.id, sizeof(identity.id));
        if (length != sizeof(identity.id)) {
            release.id = std::string_view(identity.id, length);
            std::copy_n(identity.manifest_sha256, release.manifest_sha256.size(),
                release.manifest_sha256.begin());
            std::copy_n(identity.system_sha256, release.system_sha256.size(),
                release.system_sha256.begin());
        }
        (void)aot::select(uml::cpu::AotSelection::automatic,
            release.id.empty() ? nullptr : &release, {});
        OH_LOG_Print(LOG_APP, LOG_INFO, 0, "UMLAOT", "selection=%{public}s release=%{public}s",
            aot::enabled() ? "aot" : "gadget", release.id.empty() ? "-" : identity.id);
    }

    ~AotSession() { uml::cpu::arm64::aot::end_session(); }
};
#endif

struct Publication {
    bool published;

    explicit Publication(uml::ohos::SessionState &session)
    {
        uml::ohos::SessionState *expected = nullptr;
        published = uml::ohos::active_session.compare_exchange_strong(expected, &session);
    }

    ~Publication()
    {
        if (published)
            uml::ohos::active_session.store(nullptr, std::memory_order_release);
    }
};

void watch_console(uml::ohos::SessionState &session)
{
    pollfd sources[] = {{session.stop_fd, POLLIN, 0}, {session.console_fd, POLLRDHUP, 0}};
    int ready;
    do {
        ready = poll(sources, std::size(sources), -1);
    } while (ready < 0 && errno == EINTR);
    if (ready < 0 || sources[1].revents != 0)
        session.request_stop();
}

extern "C" void uml_ohos_enable_a32_trace(const char *cache_dir);

int run(const uml_ohos_shell_args &args, uml_ohos_shell_result &result)
{
    uml_ohos_set_worker_stage("boot-arguments");
    uml_ohos_enable_a32_trace(args.cache_dir);
    const uml_ohos_shell_diagnostics diagnostics = args.diagnostics ? *args.diagnostics : uml_ohos_shell_diagnostics{};
    uml::ohos::BootDiskArguments disks;
    if (const int error = uml::ohos::BuildBootDiskArguments(args.disk_path, args.readonly_disk_path,
            diagnostics.scratch_disk_path, disks))
        return error;
    std::vector<std::string> guest_arguments;
    if (const int error = copy_guest_arguments(args, guest_arguments))
        return error;
    const auto memory = args.guest_memory_bytes;
    if (memory == 0 || memory % GuestMemoryGranularity != 0)
        return EINVAL;
    const auto layout = uml::runtime::DeviceNativeKernelGeometry::derive_at(
        memory, DARWIN_UML_NATIVE_ADDRESS_START);
    if (!layout.valid)
        return EINVAL;
    // The session may choose its vCPU count at start; an absent value keeps
    // the worker's build-time default so diagnostic launches stay unchanged.
    unsigned cpuCount = args.cpu_count;
    if (cpuCount == 0) {
#ifdef UML_OHOS_SMP_CPU_COUNT
        cpuCount = UML_OHOS_SMP_CPU_COUNT;
#else
        cpuCount = 1;
#endif
    }
#ifdef UML_OHOS_A64_JIT
    /* The upstream JIT geometry defaults to half of guest memory. One
     * executor serves each configured vCPU. Publish the pair before the first
     * executor exists; a later session with another size keeps the first
     * pair. */
    (void)uml::cpu::arm64::set_jit_cache_budget(memory / 2, cpuCount);
#endif
    std::string ram = "mem=" + std::to_string(memory >> 20) + "M";
    uml_ohos_set_worker_stage("session-arguments");
    const bool shares = std::any_of(std::begin(args.share_fds), std::end(args.share_fds),
        [](int fd) { return fd >= 0; });
    if (shares) {
#ifndef UML_OHOS_HOSTFS
        return ENOTSUP;
#else
        for (const int fd : args.share_fds) {
            if (fd == -1)
                continue;
            struct stat status{};
            if (fd < 3)
                return EINVAL;
            if (fstat(fd, &status) < 0)
                return errno;
            if (!S_ISDIR(status.st_mode))
                return ENOTDIR;
        }
#endif
    }
    if ((args.scanout_fd >= 0) != (args.scanout_notify_fd >= 0) ||
        (args.keyboard_fd >= 0) != (args.mouse_fd >= 0) ||
        (args.touch_fd >= 0 && (args.keyboard_fd < 0 || args.mouse_fd < 0)) ||
        args.cpu_count > UML_OHOS_MAX_CPUS ||
        (args.control_fd >= 0 &&
            (args.control_fd < 3 || !args.enable_vsock || !args.control_port || !args.control_timeout_ms)))
        return EINVAL;
#ifndef UML_OHOS_VIRTIO_VSOCK
    if (args.enable_vsock)
        return ENOTSUP;
#endif
#ifndef UML_OHOS_VIRTIO_POC
    if (diagnostics.virtio_console)
        return ENOTSUP;
#endif
    uml_ohos_set_worker_stage("host-capabilities");
#if DARWIN_UML_X86_64_USERSPACE_ONLY
    /* The x86 engine runs without FEAT_LSE2: it takes the split lock for a
     * locked operand that is not naturally aligned and keeps each executor's
     * translations to itself there. FEAT_LSE stays required. */
    constexpr unsigned long required = HWCAP_FP | HWCAP_ASIMD | HWCAP_ATOMICS;
    if ((getauxval(AT_HWCAP) & required) != required)
        return ENOTSUP;
#else
    const auto *caps = uml::ohos::a64_host_capabilities();
    if (!caps)
        return ENOTSUP;
#endif
    uml_ohos_set_worker_stage("libc-resolver");
    Resolver resolver;
#ifdef UML_OHOS_DISK_EIO_PROBE
    if (diagnostics.inject_disk_write_error) {
        if (!args.disk_path || args.readonly_disk_path)
            return EINVAL;
        if (const int armed = diskFault.Arm(args.disk_path))
            return armed;
        resolver.probeDiskWrite = true;
    }
#else
    if (diagnostics.inject_disk_write_error)
        return ENOTSUP;
#endif
    if (!resolver.libc)
        return ENOENT;
    uml_ohos_set_worker_stage("window-map");
    Window window(layout);
    if (window.base == MAP_FAILED)
        return errno;
    uml_ohos_elf_image image{};
    uml_ohos_set_worker_stage("elf-load");
    const int load = uml_ohos_elf_load(args.kernel_fd, window.base, window.length,
        layout.load_bias, resolve, &resolver, &image);
    result.resolved_imports = resolver.count;
    if (load)
        return load;
    if (!image.entry || resolver.count != std::size(Imports))
        return ENOEXEC;
    uml_ohos_set_worker_stage("memory-begin");
    if (uml_ohos_memory_begin(window.base, window.length, image.length, args.cache_dir) < 0)
        return errno;
    window.admitted = true;
    uml_ohos_set_worker_stage("initramfs");
    Initramfs initramfs;
    const int copy = initramfs.copy_from(args);
    if (copy)
        return copy;
    uml_ohos_set_worker_stage("stop-descriptor");
    StopDescriptor stop;
    if (stop.fd < 0)
        return errno;
#ifdef UML_OHOS_NETWORK_BACKEND
    uml_ohos_set_worker_stage("network");
    std::unique_ptr<void, decltype(&uml_slirp_net_destroy)> network(
        args.enable_network ? uml_slirp_net_create() : nullptr, uml_slirp_net_destroy);
    if (args.enable_network && !network)
        return ENOMEM;
    if (network) {
        for (uint32_t index = 0; index < args.host_forward_count; ++index) {
            const int error = uml_slirp_net_add_forward(network.get(), args.host_forwards[index]);
            if (error) {
                OH_LOG_Print(LOG_APP, LOG_ERROR, 0, "UMLNet",
                    "host_forward_rejected index=%{public}u error=%{public}d",
                    index, -error);
                return EINVAL;
            }
        }
        if (args.host_forward_count)
            OH_LOG_Print(LOG_APP, LOG_INFO, 0, "UMLNet",
                "host_forwards=%{public}u", args.host_forward_count);
    }
#else
    if (args.enable_network)
        return ENOTSUP;
#endif
    uml_ohos_set_worker_stage("session-publication");
    uml::ohos::SessionState session{.stop_fd = stop.fd, .console_fd = args.console_fd};
#ifdef UML_OHOS_NETWORK_BACKEND
    session.network = network.get();
#endif
    const Publication publication(session);
    if (!publication.published)
        return EBUSY;
    if (diagnostics.verify_image)
        return uml::ohos::verify_guest_abi(session);
#if UML_AOT
    const AotSession aot_session(args.aot_release);
#endif
#if DARWIN_UML_X86_64_USERSPACE_ONLY
    uml::ohos::log_x86_execution_engine();
#endif

#if defined(UML_OHOS_VIRTIO_POC) || defined(UML_OHOS_GPU_2D)
    uml::ohos::VirtioBackend virtio;
#endif
#ifdef UML_OHOS_VIRTIO_AUDIO
    uml::ohos::VirtioBackend audio;
#endif
#ifdef UML_OHOS_VIRTIO_INPUT
    uml::ohos::VirtioBackend keyboard, mouse, touch;
#endif
#ifdef UML_OHOS_VIRTIO_VSOCK
    uml::ohos::VsockService vsock;
    uml_ohos_set_worker_stage("virtio-vsock");
    if (args.enable_vsock) {
        const int error = vsock.start(args.cache_dir);
        if (error)
            return error;
    }
    std::string vsockArgument = vsock.argument();
#endif
#ifdef UML_OHOS_VIRTIO_GNSS
    uml::ohos::GnssService gnss;
    {
        const int error = gnss.start(args.cache_dir);
        if (error)
            return error;
    }
    std::string gnssArgument = gnss.argument();
#endif
#ifdef UML_OHOS_VIRTIO_BATTERY
    uml::ohos::BatteryService battery;
    {
        const int error = battery.start(args.cache_dir);
        if (error)
            return error;
    }
    std::string batteryArgument = battery.argument();
#endif
#ifdef UML_OHOS_VIRTIO_CAMERA
    uml::ohos::CameraService camera;
    {
        const int error = camera.start(args.cache_dir);
        if (error)
            return error;
    }
    std::string cameraArgument = camera.argument();
#endif
#ifdef UML_OHOS_VIRTIO_POC
    if (diagnostics.virtio_console) {
        const int error = virtio.start(args.cache_dir, 3, uml::ohos::makeVirtioConsole);
        if (error)
            return error;
    }
#endif
    if (args.scanout_fd >= 0 && args.scanout_notify_fd >= 0) {
#ifdef UML_OHOS_GPU_2D
        std::uint32_t displayDpi = 0;
#ifndef UML_OHOS_GPU_NATIVE_BUFFER_PROBE
        if (const char *text = std::getenv("UML_OHOS_SCANOUT_EDID_DPI")) {
            char *end = nullptr;
            const auto value = std::strtoul(text, &end, 10);
            if (end != text && !*end && value <= 2000)
                displayDpi = static_cast<std::uint32_t>(value);
        }
#endif
        // The backend invokes this factory after the guest connects. Only
        // borrow run's arguments, which outlive the backend and its thread.
        uml_ohos_set_worker_stage("virtio-gpu");
        const int error = virtio.start(args.cache_dir, 16, [&args, displayDpi](int) {
#ifdef UML_OHOS_VIRTIO_VIRGL
            return uml::ohos::makeVirtioGpuVirgl(args.cache_dir, args.scanout_fd, args.scanout_notify_fd,
                uml::ohos::scanoutExtent(args.scanout_width, args.scanout_height), displayDpi);
#elif defined(UML_OHOS_GPU_NATIVE_BUFFER_PROBE)
            (void)displayDpi;
            return uml::ohos::makeNativeBufferProbeGpu(args.cache_dir, args.scanout_fd, args.scanout_notify_fd);
#else
            const auto bootExtent = uml::ohos::scanoutExtent(args.scanout_width, args.scanout_height);
            return uml::ohos::makeVirtioGpu2d(args.scanout_fd, args.scanout_notify_fd, bootExtent.width,
                bootExtent.height, displayDpi);
#endif
        }, 0, uml::ohos::VirtioBackend::ConnectionMode::Reconnect);
        if (error)
            return error;
#else
        return ENOTSUP;
#endif
    }
    if (args.keyboard_fd >= 0 || args.mouse_fd >= 0) {
#ifdef UML_OHOS_VIRTIO_INPUT
        if (args.keyboard_fd < 0 || args.mouse_fd < 0)
            return EINVAL;
        uml_ohos_set_worker_stage("virtio-input");
        int error = keyboard.start(args.cache_dir, 18, [&](int) {
#ifdef UML_OHOS_INPUT_SYSTEM_KEYS
            return uml::ohos::makeVirtioInput(uml::ohos::InputDevice::SystemKeys, args.keyboard_fd);
#else
            return uml::ohos::makeVirtioInput(uml::ohos::InputDevice::Keyboard, args.keyboard_fd);
#endif
        }, 2);
        if (error)
            return error;
        error = mouse.start(args.cache_dir, 18, [&](int) {
            return uml::ohos::makeVirtioInput(uml::ohos::InputDevice::Mouse, args.mouse_fd);
        }, 3);
        if (error)
            return error;
        if (args.touch_fd >= 0) {
            // The absolute device's axis range is the boot scanout extent:
            // the guest output and the app's touch mapping share those
            // pixels for the session's lifetime. Android needs a direct
            // touchscreen (INPUT_PROP_DIRECT plus the multi-touch axes);
            // the Linux products keep the absolute pointer.
            const auto extent = uml::ohos::scanoutExtent(args.scanout_width, args.scanout_height);
            error = touch.start(args.cache_dir, 18, [&args, extent](int) {
#ifdef UML_OHOS_INPUT_TOUCHSCREEN
                return uml::ohos::makeVirtioInput(uml::ohos::InputDevice::Touchscreen, args.touch_fd,
                    extent.width, extent.height);
#else
                return uml::ohos::makeVirtioInput(uml::ohos::InputDevice::Touch, args.touch_fd,
                    extent.width, extent.height);
#endif
            }, 4);
            if (error)
                return error;
        }
#else
        return ENOTSUP;
#endif
    }
#ifdef UML_OHOS_VIRTIO_AUDIO
    if (args.enable_audio) {
        // Platform IDs 0-4 are the console/GPU, the battery and the input
        // devices; vsock takes 5, so the sound device takes 6.
        uml_ohos_set_worker_stage("virtio-audio");
        const int error = audio.start(args.cache_dir, 25, [](int) {
            return uml::ohos::makeVirtioSound();
        }, 6, uml::ohos::VirtioBackend::ConnectionMode::Reconnect);
        if (error)
            return error;
        OH_LOG_Print(LOG_APP, LOG_INFO, 0, "UMLAudio", "virtio-snd enabled");
    } else {
        OH_LOG_Print(LOG_APP, LOG_INFO, 0, "UMLAudio", "virtio-snd disabled by session arguments");
    }
#endif
#if defined(UML_OHOS_VIRTIO_POC) || defined(UML_OHOS_GPU_2D)
    std::string virtioArgument = virtio.argument();
#endif
#ifdef UML_OHOS_VIRTIO_AUDIO
    std::string audioArgument = audio.argument();
#endif
#ifdef UML_OHOS_VIRTIO_INPUT
    std::string keyboardArgument = keyboard.argument();
    std::string mouseArgument = mouse.argument();
    std::string touchArgument = touch.argument();
#endif
    std::string initrd;
    if (initramfs.provided())
        initrd = "initrd=" + initramfs.path;
    char name[] = "uml";
    char tty[] = "console=tty0";
    char hvc[] = "console=hvc0";
    char loglevel[] = "loglevel=7";
    char panic[] = "panic=0";
    // Android's gbinder pings the container servicemanager while it is still
    // starting; the binder debug messages otherwise fill the console and evict
    // the boot logs the app exports for diagnosis.
    char binder_debug[] = "binder.debug_mask=0";
    // lmkd needs /proc/pressure; keep PSI enabled explicitly in case the
    // configuration ships with the interface disabled by default.
    char psi[] = "psi=1";
    // The upstream default for extra stdio consoles is xterm, which is not
    // built on OHOS. Only the tty0 test profile needs a legacy stdio channel.
    char no_legacy_channels[] = "con=none";
    auto consoleFd = std::to_string(args.console_fd);
    std::string tty0_channel = "con0=fd:" + consoleFd + ",fd:" + consoleFd;
    std::string management = args.management_dir ? std::string("uml_dir=") + args.management_dir : std::string{};
    std::vector<char *> argv{name, ram.data(), args.hvc_console ? hvc : tty, loglevel, panic,
        binder_debug, psi};
    // A direct root boot omits initrd=; the kernel then mounts the root= and
    // runs the init= passed through guest_args.
    if (!initrd.empty())
        argv.push_back(initrd.data());
    argv.push_back(no_legacy_channels);
#ifdef UML_OHOS_SMP_CPUS
    // The build-time value is only the fallback; the app passes the session's
    // chosen count through uml_ohos_shell_args. The kernel clamps it to
    // CONFIG_NR_CPUS.
    std::string vcpus = "ncpus=" + std::to_string(cpuCount);
    argv.push_back(vcpus.data());
#endif
    if (!args.hvc_console)
        argv.push_back(tty0_channel.data());
    if (!disks.system.empty())
        argv.push_back(disks.system.data());
    if (!disks.data.empty())
        argv.push_back(disks.data.data());
    if (args.management_dir)
        argv.push_back(management.data());
    std::string hostfs;
    if (shares) {
        hostfs = "hostfs_fds=" + std::to_string(args.share_fds[0]) + "," + std::to_string(args.share_fds[1]);
        argv.push_back(hostfs.data());
    }
#if defined(UML_OHOS_VIRTIO_POC) || defined(UML_OHOS_GPU_2D)
    if (!virtioArgument.empty())
        argv.push_back(virtioArgument.data());
#endif
    /* The image's SELinux policy labels the battery's power-supply class by
     * its position among the Virtio devices: straight after the GPU, as the
     * Apple launchers pass it. Push it before every other device argument so
     * the guest registers it as virtio1. */
#ifdef UML_OHOS_VIRTIO_BATTERY
    if (!batteryArgument.empty())
        argv.push_back(batteryArgument.data());
#endif
#ifdef UML_OHOS_VIRTIO_INPUT
    if (!keyboardArgument.empty()) {
        argv.push_back(keyboardArgument.data());
        argv.push_back(mouseArgument.data());
        if (!touchArgument.empty())
            argv.push_back(touchArgument.data());
    }
#endif
#ifdef UML_OHOS_VIRTIO_VSOCK
    if (!vsockArgument.empty())
        argv.push_back(vsockArgument.data());
#endif
#ifdef UML_OHOS_VIRTIO_GNSS
    if (!gnssArgument.empty())
        argv.push_back(gnssArgument.data());
#endif
#ifdef UML_OHOS_VIRTIO_CAMERA
    if (!cameraArgument.empty())
        argv.push_back(cameraArgument.data());
#endif
#ifdef UML_OHOS_VIRTIO_AUDIO
    if (!audioArgument.empty())
        argv.push_back(audioArgument.data());
#endif
    for (auto &parameter : guest_arguments)
        argv.push_back(parameter.data());
    argv.push_back(nullptr);
    char *envp[] = {nullptr};
    const auto entry = reinterpret_cast<int (*)(int, char **, char **)>(image.entry);
#ifdef UML_OHOS_VIRTIO_VSOCK
    // Every fallible setup step has succeeded here and the vsock gateway of
    // this run is live. The relay must be armed before entry: after it
    // returns the session is over, and one-shot connects cannot wait for a
    // later moment inside the run.
    ControlRelay control;
    if (args.control_fd >= 3) {
        const uml_session_relay_config config{args.control_fd, connect_vsock_with_retry,
            args.control_port, args.control_timeout_ms};
        if (const int relayError = uml_session_relay_start(&control.relay, &config))
            return relayError;
    }
#endif
    std::thread watcher;
    try {
        watcher = std::thread(watch_console, std::ref(session));
    } catch (const std::system_error &error) {
        return error.code().value();
    } catch (const std::bad_alloc &) {
        return ENOMEM;
    }
#ifdef UML_OHOS_X86_ACCOUNTING
    const auto registrations_before = uml::cpu::x86_64::registration_totals().registrations;
    const auto writes_before = uml::memory::FrameAccounting::diagnostics().kernel_frame_writes;
#endif
    static const int capture_signals[] = {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT};
    std::array<struct sigaction, std::size(capture_signals)> previous_capture{};
    bool capture_armed = false;
    const int capture_length = std::snprintf(kernelCrashCapture.path,
        sizeof(kernelCrashCapture.path), "%s/uml-crash.txt", args.cache_dir);
    if (capture_length > 0 &&
        static_cast<size_t>(capture_length) < sizeof(kernelCrashCapture.path)) {
        size_t installed = 0;
        for (; installed < std::size(capture_signals); ++installed) {
            struct sigaction action{};
            action.sa_sigaction = kernel_crash_handler;
            sigemptyset(&action.sa_mask);
            action.sa_flags = SA_SIGINFO;
            if (sigaction(capture_signals[installed], &action, &previous_capture[installed]) != 0)
                break;
        }
        if (installed == std::size(capture_signals)) {
            kernelCrashCapture.active = 1;
            capture_armed = true;
        } else {
            for (size_t index = 0; index < installed; ++index)
                sigaction(capture_signals[index], &previous_capture[index], nullptr);
        }
    }
    uml_ohos_set_worker_stage("kernel-entry");
    result.entry_result = entry(static_cast<int>(argv.size() - 1), argv.data(), envp);
    result.shutdown_kind = session.shutdown_kind.load(std::memory_order_acquire);
    if (capture_armed) {
        kernelCrashCapture.active = 0;
        for (size_t index = 0; index < std::size(capture_signals); ++index)
            sigaction(capture_signals[index], &previous_capture[index], nullptr);
    }
    session.request_stop();
    watcher.join();
#ifdef UML_OHOS_X86_ACCOUNTING
    const auto registrations = uml::cpu::x86_64::registration_totals().registrations - registrations_before;
    const auto writes = uml::memory::FrameAccounting::diagnostics().kernel_frame_writes - writes_before;
    OH_LOG_Print(LOG_APP, LOG_INFO, 0, "UMLX86",
        "uml-x86 accounting holder_registrations=%{public}llu kernel_frame_writes=%{public}llu",
        static_cast<unsigned long long>(registrations), static_cast<unsigned long long>(writes));
#endif
    return 0;
}

} // namespace

#ifndef UML_OHOS_VIRTIO_VSOCK
extern "C" int uml_ohos_shell_connect_vsock(uint32_t, uint32_t)
{
    return -ENOTSUP;
}
#endif

extern "C" int uml_ohos_shell_run(const uml_ohos_shell_args *args, uml_ohos_shell_result *result)
{
    if (!args || !result || args->abi_version != UML_OHOS_SHELL_ABI_VERSION || args->console_fd < 3 ||
        !args->cache_dir || *args->cache_dir != '/' ||
        (args->disk_path && (*args->disk_path != '/' || std::strpbrk(args->disk_path, ",:\n\r"))) ||
        (args->management_dir && (*args->management_dir != '/' || std::strpbrk(args->management_dir, " \t\n\r"))) ||
        args->host_forward_count > UML_OHOS_MAX_HOST_FORWARDS ||
        (args->host_forward_count && !args->enable_network))
        return EINVAL;
    if (uml::ohos::check_initramfs_descriptor(
            args->initramfs_fd, args->initramfs_offset, args->initramfs_length))
        return EINVAL;
    for (uint32_t index = 0; index < args->host_forward_count; ++index) {
        const std::size_t length =
            strnlen(args->host_forwards[index], UML_OHOS_MAX_HOST_FORWARD_BYTES);
        if (length == 0 || length == UML_OHOS_MAX_HOST_FORWARD_BYTES)
            return EINVAL;
    }
    *result = {.entry_result = -1};
    try {
        return run(*args, *result);
    } catch (const std::bad_alloc &) {
        return ENOMEM;
    }
}

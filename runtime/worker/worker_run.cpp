// SPDX-License-Identifier: GPL-2.0-or-later
#include "worker_run.hpp"
#include "disk_image.hpp"
#include "session/worker_gnss.h"
#include "uml_darwin_abi_identity.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <dlfcn.h>
#include <fcntl.h>
#include <hilog/log.h>
#include <limits>
#include <new>
#include <string>
#include <sys/auxv.h>
#include <sys/socket.h>
#include <unistd.h>

// The worker thread's progress marker (session/session_state.cpp); the exit
// report prints it so an error names the step that returned it.
extern "C" const char *uml_ohos_worker_stage(void) noexcept;
extern "C" void uml_ohos_set_worker_stage(const char *stage) noexcept;

#ifdef UML_OHOS_VIRTIO_GNSS
#include "virtio/gnss.hpp"
#endif
#ifdef UML_OHOS_VIRTIO_CAMERA
#include "virtio/camera.hpp"
#endif

extern "C" __attribute__((visibility("default"))) const char UmlWorkerLaunchContract[] =
    "UML_LAUNCH_SHA256=" UML_LAUNCH_CONTRACT;
#if UML_AOT
extern "C" __attribute__((visibility("default"))) const char UmlWorkerAotBlob[] =
    "UML_AOT_BLOB_SHA256=" UML_OHOS_AOT_BLOB_SHA256;
#endif

#ifdef UML_OHOS_VIRTIO_CAMERA
extern "C" __attribute__((visibility("default"))) int UmlWorkerGetCameraState(void)
{
    return uml::ohos::CameraService::state();
}
#endif
extern "C" __attribute__((visibility("default"))) const char UmlWorkerImports[] =
    "UML_KERNEL_IMPORTS_SHA256=" UML_KERNEL_IMPORT_CONTRACT;
#define UML_STRINGIFY_INNER(value) #value
#define UML_STRINGIFY(value) UML_STRINGIFY_INNER(value)
extern "C" __attribute__((visibility("default"))) const char UmlWorkerBridgeIdentity[] =
    "UML_BRIDGE_ABI=" UML_STRINGIFY(DARWIN_UML_ABI_VERSION) ":"
    UML_STRINGIFY(DARWIN_UML_ABI_FINGERPRINT);
#undef UML_STRINGIFY
#undef UML_STRINGIFY_INNER
extern "C" __attribute__((visibility("default"))) const char UmlWorkerRenderer[] =
    "UML_WORKER_RENDERER=" UML_WORKER_RENDERER;
extern "C" __attribute__((visibility("default"))) const char UmlWorkerInput[] =
#if defined(UML_OHOS_INPUT_TOUCHSCREEN)
    "UML_WORKER_INPUT=touchscreen";
#elif defined(UML_OHOS_VIRTIO_INPUT)
    "UML_WORKER_INPUT=absolute-pointer";
#else
    "UML_WORKER_INPUT=none";
#endif
#ifdef UML_WORKER_NATIVE_BUFFER_IMAGE
extern "C" __attribute__((visibility("default"))) const char UmlWorkerNativeBufferImage[] =
    "UML_WORKER_NATIVE_BUFFER_IMAGE=1";
#endif

namespace {

int OpenKernelImage()
{
    Dl_info info{};
    if (dladdr(reinterpret_cast<const void *>(&OpenKernelImage), &info) == 0) {
        errno = ENOENT;
        return -1;
    }
    const char *end = std::strrchr(info.dli_fname, '/');
    if (!end) {
        errno = ENOENT;
        return -1;
    }
    const auto path = std::string(info.dli_fname, end + 1) + "libuml_kernel_image.so";
    return open(path.c_str(), O_RDONLY | O_CLOEXEC);
}

int RunTyped(const WorkerLaunchRequest &request, uml_ohos_shell_result &result)
{
    auto session = request.session;
    DiskImage disk;
    std::array<const char *, UML_OHOS_MAX_GUEST_ARGS> guestArgs;
    if (request.disk_name) {
        if (!request.disk_directory || *request.disk_directory != '/' || !*request.disk_name ||
            std::strchr(request.disk_name, '/') || std::strcmp(request.disk_name, ".") == 0 ||
            std::strcmp(request.disk_name, "..") == 0 || session.disk_path || !request.disk_size ||
            request.disk_size > static_cast<std::uint64_t>(std::numeric_limits<off_t>::max()) ||
            request.legacy_disk_size > request.disk_size ||
            (request.legacy_disk_size && (!request.grow_filesystem_arg ||
                session.guest_arg_count >= guestArgs.size() ||
                (session.guest_arg_count && !session.guest_args))) ||
            request.disk_seed.fd < 3)
            return EINVAL;
        uml_ohos_set_worker_stage("disk-prepare");
        const int error = disk.Prepare(request.disk_directory, request.disk_name, request.disk_seed.fd,
            request.disk_seed.offset, request.disk_seed.length, request.disk_size, request.legacy_disk_size);
        if (error)
            return error;
        session.disk_path = disk.path.c_str();
        if (disk.NeedsFilesystemGrow()) {
            std::copy_n(session.guest_args, session.guest_arg_count, guestArgs.begin());
            guestArgs[session.guest_arg_count++] = request.grow_filesystem_arg;
            session.guest_args = guestArgs.data();
        }
    }
    return RunWorkerKernel(session, result);
}

} // namespace

int RunWorkerKernel(uml_ohos_shell_args &session, uml_ohos_shell_result &result)
{
    uml_ohos_set_worker_stage("kernel-image-open");
    const int kernel = OpenKernelImage();
    if (kernel < 0)
        return errno;
    session.kernel_fd = kernel;
    uml_ohos_set_worker_stage("kernel-run");
    const int error = uml_ohos_shell_run(&session, &result);
    close(kernel);
    return error;
}

void ReportWorkerResult(int report_fd, bool verify, int error, const uml_ohos_shell_result &result)
{
    if (report_fd >= 3) {
        ShellExitReport report{};
        report.version = ShellReportVersion;
        report.error = error;
        report.entry = result.entry_result;
        report.shutdown = result.shutdown_kind;
        const char *stage = uml_ohos_worker_stage();
        std::strncpy(report.stage, stage ? stage : "", sizeof(report.stage) - 1);
        report.stage[sizeof(report.stage) - 1] = '\0';
        const auto *bytes = reinterpret_cast<const char *>(&report);
        for (std::size_t offset = 0; offset < sizeof(report);) {
            const auto sent = send(report_fd, bytes + offset, sizeof(report) - offset, MSG_NOSIGNAL);
            if (sent < 0 && errno == EINTR)
                continue;
            if (sent <= 0)
                break;
            offset += sent;
        }
    }
    // Release devices keep ERROR lines only, so this line carries everything
    // a field report needs: the step that returned the status, and the host
    // features the x86 engine's entry gate reads (FEAT_LSE is HWCAP bit 8,
    // FEAT_LSE2 is bit 25).
    OH_LOG_Print(LOG_APP, error ? LOG_ERROR : LOG_INFO, 0, "UMLShell",
        "worker_result pid=%{public}d tid=%{public}d verify=%{public}d errno=%{public}d imports=%{public}u "
        "entry=%{public}d shutdown=%{public}d stage=%{public}s hwcap=0x%{public}lx hwcap2=0x%{public}lx "
        "pagesize=%{public}ld",
        getpid(), gettid(), verify, error, result.resolved_imports,
        result.entry_result, result.shutdown_kind, uml_ohos_worker_stage(),
        getauxval(AT_HWCAP), getauxval(AT_HWCAP2), sysconf(_SC_PAGESIZE));
}

extern "C" __attribute__((visibility("default"))) void UmlWorkerRun(const WorkerLaunchRequest *request)
{
    if (!request || request->version != WorkerLaunchVersion || request->size != sizeof(*request)) {
        OH_LOG_Print(LOG_APP, LOG_ERROR, 0, "UMLShell", "incompatible worker launch request");
        return;
    }
    uml_ohos_shell_result result{};
    result.entry_result = -1;
    int error;
    try {
        error = RunTyped(*request, result);
    } catch (const std::bad_alloc &) {
        error = ENOMEM;
    }
    const auto *diagnostics = request->session.diagnostics;
    ReportWorkerResult(request->report_fd, diagnostics && diagnostics->verify_image, error, result);
}

// Optional stream connector for desktop services with independent lifetimes.
extern "C" __attribute__((visibility("default"))) int UmlWorkerConnectVsock(
    std::uint32_t guest_port, std::uint32_t timeout_ms)
{
    return uml_ohos_shell_connect_vsock(guest_port, timeout_ms);
}

#ifdef UML_OHOS_VIRTIO_GNSS
// The App's fixes for the guest's receiver, while its location switch is on.
extern "C" __attribute__((visibility("default"))) int UmlWorkerGnssReport(
    const struct UmlWorkerGnssFix *fix)
{
    return uml_ohos_shell_gnss_report(fix);
}

extern "C" __attribute__((visibility("default"))) int UmlWorkerGnssClear(void)
{
    return uml_ohos_shell_gnss_clear();
}

extern "C" __attribute__((visibility("default"))) int UmlWorkerGnssPowered(void)
{
    return uml_ohos_shell_gnss_powered();
}

// The App's power observer: the guest opens its receiver when a location
// client appears, and the App locates only while it is open.
extern "C" __attribute__((visibility("default"))) void UmlWorkerGnssSetPowerHook(
    UmlWorkerGnssPowerHook hook, void *context)
{
    uml_ohos_shell_gnss_set_power_hook(hook, context);
}
#endif

// SPDX-License-Identifier: GPL-2.0-or-later
//
// The App's location feed for the guest's virtio-gnss receiver. The worker
// owns the receiver (Virtio device 65534); these calls hand it the HarmonyOS
// location service's fixes while the App's location switch is on, and report
// when Android powers the receiver, which is when locating is worth doing.
// The device reaches the guest as /dev/gnss0, which its GNSS HAL reads.

#include <napi/native_api.h>

#include <cmath>
#include <cstdint>
#include <dlfcn.h>
#include <hilog/log.h>
#include <mutex>

#include "session/worker_gnss.h"

namespace {

using ReportFn = int (*)(const UmlWorkerGnssFix *);
using SimpleFn = int (*)(void);

napi_threadsafe_function powerCallback = nullptr;
std::mutex callbackLock;

void *OpenWorker()
{
    void *worker = dlopen("libuml_shell_worker.so", RTLD_NOW | RTLD_NOLOAD);
    if (!worker)
        OH_LOG_Print(LOG_APP, LOG_ERROR, 0, "OhdroidGnss", "worker not loaded: %{public}s", dlerror());
    return worker;
}

double NumberArgument(napi_env env, napi_value value)
{
    double number = NAN;
    napi_get_value_double(env, value, &number);
    return number;
}

napi_value NumberValue(napi_env env, int value)
{
    napi_value result {};
    napi_create_int32(env, value, &result);
    return result;
}

void PowerCallJs(napi_env env, napi_value jsCallback, void *, void *data)
{
    if (env != nullptr && jsCallback != nullptr) {
        napi_value argument {};
        napi_get_boolean(env, data != nullptr, &argument);
        napi_value undefined {};
        napi_get_undefined(env, &undefined);
        napi_call_function(env, undefined, jsCallback, 1, &argument, nullptr);
    }
}

void PowerHook(int powered, void *)
{
    // The argument only says which way the hook fired.
    static int poweredFlag = 1;
    const std::lock_guard lock(callbackLock);
    if (powerCallback != nullptr)
        napi_call_threadsafe_function(powerCallback, powered ? &poweredFlag : nullptr,
            napi_tsfn_nonblocking);
}

napi_value Report(napi_env env, napi_callback_info info)
{
    std::size_t argc = 9;
    napi_value argv[9] = {nullptr};
    napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
    if (argc < 9)
        return NumberValue(env, -22); // EINVAL
    UmlWorkerGnssFix fix {};
    fix.version = UML_WORKER_GNSS_FIX_VERSION;
    fix.size = sizeof(fix);
    fix.latitude = NumberArgument(env, argv[0]);
    fix.longitude = NumberArgument(env, argv[1]);
    fix.altitude = NumberArgument(env, argv[2]);
    fix.horizontal_accuracy = NumberArgument(env, argv[3]);
    fix.vertical_accuracy = NumberArgument(env, argv[4]);
    fix.speed = NumberArgument(env, argv[5]);
    fix.course = NumberArgument(env, argv[6]);
    const double utcMs = NumberArgument(env, argv[7]);
    bool approximate = false;
    napi_get_value_bool(env, argv[8], &approximate);
    fix.utc_ns = std::isfinite(utcMs) ? static_cast<std::int64_t>(utcMs * 1e6) : 0;
    fix.approximate = approximate ? 1 : 0;
    void *worker = OpenWorker();
    if (!worker)
        return NumberValue(env, -107); // ENOTCONN
    const auto report = reinterpret_cast<ReportFn>(dlsym(worker, "UmlWorkerGnssReport"));
    const int result = report ? report(&fix) : -95; // ENOTSUP
    dlclose(worker);
    return NumberValue(env, result);
}

napi_value Clear(napi_env env, napi_callback_info)
{
    void *worker = OpenWorker();
    if (worker) {
        const auto clear = reinterpret_cast<SimpleFn>(dlsym(worker, "UmlWorkerGnssClear"));
        if (clear)
            (void)clear();
        dlclose(worker);
    }
    napi_value value {};
    napi_get_undefined(env, &value);
    return value;
}

napi_value Powered(napi_env env, napi_callback_info)
{
    void *worker = OpenWorker();
    if (!worker)
        return NumberValue(env, -107);
    const auto powered = reinterpret_cast<SimpleFn>(dlsym(worker, "UmlWorkerGnssPowered"));
    const int result = powered ? powered() : -95;
    dlclose(worker);
    return NumberValue(env, result);
}

napi_value SetPowerHook(napi_env env, napi_callback_info info)
{
    std::size_t argc = 1;
    napi_value argv[1] = {nullptr};
    napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
    {
        const std::lock_guard lock(callbackLock);
        if (powerCallback != nullptr) {
            napi_release_threadsafe_function(powerCallback, napi_tsfn_release);
            powerCallback = nullptr;
        }
        if (argc >= 1) {
            napi_valuetype type = napi_undefined;
            napi_typeof(env, argv[0], &type);
            if (type == napi_function) {
                napi_value name {};
                napi_create_string_utf8(env, "ohdroid.gnss.power", NAPI_AUTO_LENGTH, &name);
                if (napi_create_threadsafe_function(env, argv[0], nullptr, name, 0, 1, nullptr,
                        nullptr, nullptr, PowerCallJs, &powerCallback) != napi_ok)
                    powerCallback = nullptr;
            }
        }
    }
    void *worker = OpenWorker();
    if (worker) {
        using HookFn = void (*)(UmlWorkerGnssPowerHook, void *);
        const auto setHook = reinterpret_cast<HookFn>(dlsym(worker, "UmlWorkerGnssSetPowerHook"));
        if (setHook)
            setHook(powerCallback != nullptr ? PowerHook : nullptr, nullptr);
        else
            OH_LOG_Print(LOG_APP, LOG_ERROR, 0, "OhdroidGnss",
                "worker does not export the power hook: %{public}s", dlerror());
        dlclose(worker);
    }
    napi_value value {};
    napi_get_undefined(env, &value);
    return value;
}

} // namespace

void RegisterGnss(napi_env env, napi_value exports)
{
    const napi_property_descriptor descriptors[] = {
        {"gnssReport", nullptr, Report, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"gnssClear", nullptr, Clear, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"gnssPowered", nullptr, Powered, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"gnssSetPowerHook", nullptr, SetPowerHook, nullptr, nullptr, nullptr, napi_default, nullptr},
    };
    napi_define_properties(env, exports, sizeof(descriptors) / sizeof(descriptors[0]), descriptors);
}

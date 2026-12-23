#include <cerrno>
#include <string>

#include "napi/native_api.h"
#include "shell_control.hpp"

namespace {

napi_value Hello(napi_env env, napi_callback_info info)
{
    (void)info;
    std::string text = "Hello from HarmonyOS native C++";
    text += "\nbuilt " __DATE__ " " __TIME__;
#if defined(__aarch64__)
    text += "\narch arm64-v8a";
#else
    text += "\narch other";
#endif
    text += "\npointer size " + std::to_string(sizeof(void *));

    napi_value result = nullptr;
    napi_create_string_utf8(env, text.c_str(), text.size(), &result);
    return result;
}

napi_value Add(napi_env env, napi_callback_info info)
{
    std::size_t argc = 2;
    napi_value argv[2] = { nullptr, nullptr };
    napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);

    double left = 0.0;
    double right = 0.0;
    if (argc >= 1)
        napi_get_value_double(env, argv[0], &left);
    if (argc >= 2)
        napi_get_value_double(env, argv[1], &right);

    napi_value result = nullptr;
    napi_create_double(env, left + right, &result);
    return result;
}

bool ReadString(napi_env env, napi_value value, std::string &text)
{
    std::size_t length = 0;
    if (napi_get_value_string_utf8(env, value, nullptr, 0, &length) != napi_ok)
        return false;
    text.resize(length + 1);
    if (napi_get_value_string_utf8(env, value, text.data(), text.size(), &length) != napi_ok)
        return false;
    text.resize(length);
    return true;
}

napi_value StartAlpineShell(napi_env env, napi_callback_info info)
{
    std::size_t argc = 5;
    napi_value argv[5]{};
    std::string cache, files;
    std::int32_t seed;
    std::int64_t seedOffset, seedLength;
    int status = -EINVAL;
    if (napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr) == napi_ok && argc == 5 &&
        ReadString(env, argv[0], cache) && !cache.empty() && cache.front() == '/' &&
        ReadString(env, argv[1], files) && !files.empty() && files.front() == '/' &&
        napi_get_value_int32(env, argv[2], &seed) == napi_ok && seed >= 0 &&
        napi_get_value_int64(env, argv[3], &seedOffset) == napi_ok && seedOffset >= 0 &&
        napi_get_value_int64(env, argv[4], &seedLength) == napi_ok && seedLength > 0)
        status = StartUmlShell(cache, ShellMode::Alpine, files, seed, seedOffset, seedLength);
    napi_value result = nullptr;
    napi_create_int32(env, status, &result);
    return result;
}

napi_value SendShellInput(napi_env env, napi_callback_info info)
{
    std::size_t argc = 1;
    napi_value arg = nullptr;
    std::string input;
    int status = -EINVAL;
    if (napi_get_cb_info(env, info, &argc, &arg, nullptr, nullptr) == napi_ok && argc == 1 &&
        ReadString(env, arg, input) && !input.empty())
        status = WriteUmlShell(input);
    napi_value result = nullptr;
    napi_create_int32(env, status, &result);
    return result;
}

napi_value Init(napi_env env, napi_value exports)
{
    napi_property_descriptor descriptors[] = {
        { "hello", nullptr, Hello, nullptr, nullptr, nullptr, napi_default, nullptr },
        { "add", nullptr, Add, nullptr, nullptr, nullptr, napi_default, nullptr },
        { "startAlpineShell", nullptr, StartAlpineShell, nullptr, nullptr, nullptr, napi_default, nullptr },
        { "sendShellInput", nullptr, SendShellInput, nullptr, nullptr, nullptr, napi_default, nullptr },
    };
    napi_define_properties(env, exports,
        sizeof(descriptors) / sizeof(descriptors[0]), descriptors);
    return exports;
}

} // namespace

static napi_module entryModule = {
    1, 0, nullptr, Init, "entry", nullptr, { 0 }
};

extern "C" __attribute__((constructor)) void RegisterEntryModule(void)
{
    napi_module_register(&entryModule);
}

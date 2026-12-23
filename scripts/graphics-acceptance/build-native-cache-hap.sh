#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Usage: DEVECO_HOME=... bash build-native-cache-hap.sh NEW_STAGE SIGNING_JSON
set -euo pipefail

if (( $# != 2 )); then
    printf 'usage: %s NEW_STAGE SIGNING_JSON\n' "$0" >&2
    exit 2
fi

here=$(cd -- "$(dirname -- "$0")" && pwd -P)
root=$(cd -- "$here/../.." && pwd -P)
stage=$(realpath -m -- "$1")
signing=$(realpath -e -- "$2")
export DEVECO_SDK_HOME="${DEVECO_SDK_HOME:-${DEVECO_HOME:?}/sdk}"
export HVIGORW="${HVIGORW:-$DEVECO_HOME/bin/hvigorw}"
ohpm="${OHPM:-$DEVECO_HOME/bin/ohpm}"
mkdir -- "$stage"
bash "$root/runtime/frontend/stage-sources.sh" --source=head --stage="$stage" winetong
app="$stage/winetong"
cpp="$app/entry/src/main/cpp"
ets="$app/entry/src/main/ets"
cp "$here/vulkan-upload.c" "$here/vulkan-upload-native-cache.c" "$cpp/"
cat > "$cpp/CMakeLists.txt" <<'CMAKE'
cmake_minimum_required(VERSION 3.16)
project(native_cache_probe LANGUAGES C CXX)
add_library(winetong_session SHARED napi_session.cpp upload_control.c)
target_compile_features(winetong_session PRIVATE cxx_std_17)
target_compile_options(winetong_session PRIVATE -O2)
target_link_libraries(winetong_session PRIVATE libace_napi.z.so libhilog_ndk.z.so
    libvulkan.so libnative_buffer.so libnative_window.so)
CMAKE
cat > "$cpp/upload_control.c" <<'C'
#define _POSIX_C_SOURCE 200809L
#include <hilog/log.h>
#include <stdarg.h>
#include <stdio.h>

static int log_line(const char *format, ...)
{
    char line[1024];
    va_list args;
    va_start(args, format);
    int count = vsnprintf(line, sizeof(line), format, args);
    va_end(args);
    if (count > 0 && (size_t)count < sizeof(line) && line[count - 1] == '\n')
        line[count - 1] = '\0';
    OH_LOG_Print(LOG_APP, LOG_INFO, 0, "UploadNative", "%{public}s", line);
    return count;
}

#define printf log_line
#define fprintf(stream, ...) log_line(__VA_ARGS__)
#include "vulkan-upload-native-cache.c"
C
cat > "$cpp/napi_session.cpp" <<'CPP'
#include <napi/native_api.h>
#include <string>
#include <thread>

extern "C" int run_control(const char *mode);

static napi_value Run(napi_env env, napi_callback_info info)
{
    size_t argc = 1, size = 0;
    napi_value argument = nullptr, result = nullptr;
    char mode[16]{};
    napi_get_undefined(env, &result);
    if (napi_get_cb_info(env, info, &argc, &argument, nullptr, nullptr) == napi_ok && argc == 1 &&
        napi_get_value_string_utf8(env, argument, mode, sizeof(mode), &size) == napi_ok) {
        std::string selected(mode, size);
        std::thread([selected] { run_control(selected.c_str()); }).detach();
    }
    return result;
}

static napi_value Init(napi_env env, napi_value exports)
{
    napi_property_descriptor prop = {"run", nullptr, Run, nullptr, nullptr, nullptr, napi_default, nullptr};
    napi_define_properties(env, exports, 1, &prop);
    return exports;
}

static napi_module module = {1, 0, nullptr, Init, "winetong_session", nullptr, {0}};
extern "C" __attribute__((constructor)) void RegisterModule()
{
    napi_module_register(&module);
}
CPP
printf '%s\n' 'export const run: (mode: string) => void;' >> "$cpp/types/libwinetong_session/Index.d.ts"
cat > "$ets/entryability/EntryAbility.ets" <<'ETS'
import { UIAbility, Want } from '@kit.AbilityKit';
import native from 'libwinetong_session.so';

export default class EntryAbility extends UIAbility {
  onCreate(want: Want): void {
    const mode = want.parameters?.['mode'];
    native.run(typeof mode === 'string' ? mode : 'coherent');
  }
}
ETS

(cd -- "$app" && "$ohpm" install --all)
node "$root/tools/build-signed.js" "$app" "$signing"
cp "$app/entry/build/default/outputs/default/entry-default-signed.hap" "$stage/native-cache.hap"
java -jar "$DEVECO_SDK_HOME/default/openharmony/toolchains/lib/hap-sign-tool.jar" verify-app \
    -inFile "$stage/native-cache.hap" -outCertChain "$stage/chain.cer" -outProfile "$stage/profile.p7b"

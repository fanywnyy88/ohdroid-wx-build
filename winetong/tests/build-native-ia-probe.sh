#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
set -euo pipefail

if (( $# != 3 )); then
    printf 'usage: %s SPIRV_DIR UMLMINIMAL_SIGNING_JSON NEW_OUTPUT_DIR\n' "$0" >&2
    exit 2
fi

repo=$(git -C "$(dirname -- "$0")" rev-parse --show-toplevel)
shaders=$(realpath -e -- "$1")
signing=$(realpath -e -- "$2")
out=$(realpath -m -- "$3")
toolkit=$(realpath -e -- "${DEVECO_HOME:?Set DEVECO_HOME to the DevEco CLI tools directory}")
mkdir -- "$out"
git -C "$repo" archive HEAD app runtime | tar -x -C "$out"
project="$out/app"
probe="$out/runtime/display/tests/host-gpu"
cp "$repo/graphics/guest/venus/tests/"{venus-ia-statistics.c,vulkan-render-test.h} "$probe/"

python3 - "$project" "$probe" "$shaders" <<'PY'
import json
from pathlib import Path
import struct
import sys

project, probe, shaders = map(Path, sys.argv[1:])
module = project / "entry/build-profile.json5"
profile = json.loads(module.read_text())
profile["buildOption"]["externalNativeOptions"]["arguments"] = "-DUML_OHOS_HOST_GPU_CHECK=ON"
module.write_text(json.dumps(profile, indent=2) + "\n")

def replace(path, before, after):
    source = path.read_text()
    if source.count(before) != 1:
        raise ValueError(f"Unexpected probe hook in {path}")
    path.write_text(source.replace(before, after))

entry = project / "entry/src/main"
ability = entry / "ets/entryability/EntryAbility.ets"
replace(ability, "if (hostGpu === 'gles' || hostGpu === 'gl') {",
        "if (hostGpu === 'gles' || hostGpu === 'gl' || hostGpu === 'single' || hostGpu === 'xfb') {")
replace(ability, "native.hostGpuCheck(hostGpu === 'gl')",
        "native.hostGpuCheck(hostGpu === 'xfb' ? 3 : hostGpu === 'single' ? 2 : hostGpu === 'gl' ? 1 : 0)")
napi = entry / "cpp/napi_init.cpp"
replace(napi, "#include <cstddef>", "#include <cstddef>\n#include <cstdint>")
replace(napi, "uml_host_gpu_check(bool desktop_virgl)", "uml_host_gpu_check(std::uint32_t mode)")
replace(napi, "bool desktop = false;", "std::uint32_t mode = 0;")
replace(napi, "napi_get_value_bool(env, arg, &desktop)", "napi_get_value_uint32(env, arg, &mode)")
replace(napi, "status = uml_host_gpu_check(desktop);", "status = uml_host_gpu_check(mode);")
replace(entry / "cpp/types/libentry/Index.d.ts", "hostGpuCheck: (desktopVirgl: boolean)", "hostGpuCheck: (mode: number)")

arrays = []
descriptions = []
shader_names = ["ia-stats.vert.spv", "ia-stats.geom.spv", "ia-stats-geometry.frag.spv"]
if (shaders / "ia-stats-xfb.geom.spv").is_file():
    shader_names.append("ia-stats-xfb.geom.spv")
for index, name in enumerate(shader_names):
    words = tuple(value for value, in struct.iter_unpack("<I", (shaders / name).read_bytes()))
    if not words or words[0] != 0x07230203:
        raise ValueError(f"Invalid SPIR-V header: {name}")
    symbol = f"ia_shader_{index}"
    rows = [", ".join(f"0x{word:08x}u" for word in words[i:i + 8]) for i in range(0, len(words), 8)]
    arrays.append(f"static const uint32_t {symbol}[] = {{\n    " + ",\n    ".join(rows) + "\n};")
    descriptions.append(f'    {{ "{name}", {symbol}, sizeof({symbol}) }},')
(probe / "ia-shaders.h").write_text("\n".join(arrays) + "\n" +
    "static const struct { const char *name; const uint32_t *code; size_t size; } ia_shaders[] = {\n" +
    "\n".join(descriptions) + "\n};\n")

header = probe / "vulkan-render-test.h"
text = header.read_text()
begin = text.index("    FILE *file = fopen(path, \"rb\");", text.index("static inline VkShaderModuleCreateInfo read_shader_code"))
end = text.index("\n}", begin)
header.write_text(text[:begin] + '''    for (size_t i = 0; i < sizeof(ia_shaders) / sizeof(ia_shaders[0]); ++i) {
        if (strcmp(path, ia_shaders[i].name))
            continue;
        void *code = malloc(ia_shaders[i].size);
        require(code != NULL, "shader-allocation");
        memcpy(code, ia_shaders[i].code, ia_shaders[i].size);
        return (VkShaderModuleCreateInfo) { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
            .codeSize = ia_shaders[i].size, .pCode = code };
    }
    require(0, "embedded-shader-name");
    return (VkShaderModuleCreateInfo) { 0 };''' + text[end:])

source = probe / "venus-ia-statistics.c"
text = source.read_text()
marker = "    vkGetPhysicalDeviceFeatures(physical, &features);"
assert text.count(marker) == 1
source.write_text(text.replace(marker, marker + '''
    VkPhysicalDeviceProperties adapter;
    vkGetPhysicalDeviceProperties(physical, &adapter);
    printf(VULKAN_TEST_TAG " HOST_DEVICE name=%s vendor=%x device=%x maxDrawIndirectCount=%u pipelineStats=%u\\n",
           adapter.deviceName, adapter.vendorID, adapter.deviceID, adapter.limits.maxDrawIndirectCount,
           features.pipelineStatisticsQuery);'''))
PY

cat > "$probe/host_gpu_check.c" <<'C'
#include <hilog/log.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "ia-shaders.h"

static _Thread_local jmp_buf probe_error;

static int probe_printf(const char *format, ...)
{
    char message[1024];
    va_list args;
    va_start(args, format);
    const int result = vsnprintf(message, sizeof(message), format, args);
    va_end(args);
    if (result >= 0)
        OH_LOG_Print(LOG_APP, LOG_INFO, 0, "UmlHostGpu", "%{public}s", message);
    return result;
}

#define printf probe_printf
#define fprintf(stream, ...) probe_printf(__VA_ARGS__)
#define exit(status) longjmp(probe_error, status)
#define main run_probe
#include "venus-ia-statistics.c"
#undef main
#undef exit
#undef fprintf
#undef printf

int uml_host_gpu_check(uint32_t mode)
{
    const char *const modes[] = { "0", "1", "single", "single" };
    if (mode >= sizeof(modes) / sizeof(modes[0]) ||
        setenv("WINETONG_IA_GEOMETRY_SPV", mode == 3 ? "ia-stats-xfb.geom.spv" : "ia-stats.geom.spv", 1) ||
        setenv("WINETONG_IA_GEOMETRY_XFB", mode == 3 ? "1" : "0", 1) ||
        setenv("WINETONG_IA_TAG_DRAWS", "1", 1) ||
        setenv("WINETONG_IA_FIXED_DRAW_COUNTS", modes[mode], 1))
        return 1;
    char *args[] = { "ia-statistics", "trial", "ia-stats.vert.spv", "ia-stats-geometry.frag.spv", "", "fragment-raw", NULL };
    const int result = setjmp(probe_error);
    return result ? result : run_probe(6, args);
}
C

export DEVECO_SDK_HOME="$toolkit/sdk" HVIGORW="$toolkit/bin/hvigorw"
(cd "$project" && "$toolkit/bin/ohpm" install)
node "$repo/tools/build-signed.js" "$project" "$signing"
hap="$project/entry/build/default/outputs/default/entry-default-signed.hap"
mv -- "$hap" "$out/umlminimal-native-ia-probe.hap"
sha256sum "$out/umlminimal-native-ia-probe.hap" > "$out/SHA256SUMS"
java -jar "$toolkit/sdk/default/openharmony/toolchains/lib/hap-sign-tool.jar" verify-app \
    -inFile "$out/umlminimal-native-ia-probe.hap" -outCertChain "$out/chain.cer" -outProfile "$out/profile.p7b"

/* SPDX-License-Identifier: GPL-2.0-or-later */
#define VULKAN_TEST_TAG "VENUS_TESSELLATION_LOWERING"
#include "vulkan-render-test.h"
#include "../vn_tess_lower.h"
#include "../vn_xfb_position.h"
#ifdef WINETONG_TESS_NATIVE_INPUT_PROBE
#include "../vn_vertex_replay.h"
#endif

static void write_shader_code(const char *path, const VkShaderModuleCreateInfo *shader)
{
    FILE *file = fopen(path, "wb");
    require(file && fwrite(shader->pCode, shader->codeSize, 1, file) == 1 && fclose(file) == 0, "write-shader");
}

int main(int argc, char **argv)
{
    uint32_t patch_control_points = VN_TESS_FIXTURE_CONTROL_POINTS;
    if (argc >= 3 && !strcmp(argv[1], "--patch-control-points")) {
        char *end;
        const unsigned long count = strtoul(argv[2], &end, 10);
        require(!*end && count && count <= VN_TESS_MAX_CONTROL_POINTS, "patch-control-points");
        patch_control_points = count;
        argv += 2;
        argc -= 2;
    }
#ifdef WINETONG_TESS_NATIVE_INPUT_PROBE
    if (argc == 5 && !strcmp(argv[1], "--capture-vertex")) {
        const VkShaderModuleCreateInfo source = read_shader_code(argv[2]);
        struct vn_vertex_capture_layout layout;
        struct vn_vertex_replay_shaders shaders;
        check(vn_vertex_replay_capture_inputs(&source, "main", &layout, &shaders), "capture-vertex");
        require(layout.count == 4 && layout.words_per_record == 7, "native-input-layout");
        struct vn_tess_lowered lowered = { .input_control_points = patch_control_points };
        VkShaderModuleCreateInfo compute;
        check(vn_tess_lower_vertex_captured(&source, "main", &layout, &lowered, &compute), "lower-captured-vertex");
        write_shader_code(argv[3], &shaders.capture);
        write_shader_code(argv[4], &compute);
        free((void *)compute.pCode);
        free((void *)shaders.capture.pCode);
        free((void *)source.pCode);
        return 0;
    }
#endif
    if (argc == 4 && !strcmp(argv[1], "--vertex")) {
        const VkShaderModuleCreateInfo source = read_shader_code(argv[2]);
        struct vn_tess_lowered lowered = { .input_control_points = patch_control_points };
        VkShaderModuleCreateInfo compute;
        check(vn_tess_lower_vertex(&source, "main", &lowered, &compute), "lower-vertex");
        write_shader_code(argv[3], &compute);
        for (uint32_t i = 0; i < lowered.uniform_count; i++)
            printf(VULKAN_TEST_TAG " vertex-uniform set=%u binding=%u compute-binding=%u\n",
                lowered.uniforms[i].set, lowered.uniforms[i].binding, VN_TESS_SCRATCH_BINDINGS + i);
        free((void *)compute.pCode);
        free((void *)source.pCode);
        return 0;
    }
    const bool capture_geometry = argc == 8 && !strcmp(argv[5], "--geometry-capture");
    const bool geometry = capture_geometry || (argc == 8 && !strcmp(argv[5], "--geometry"));
    require(argc == 5 || argc == 7 || geometry,
            "usage: [--patch-control-points N] control.spv evaluation.spv control.comp.spv evaluation.comp.spv"
            " [xfb-template.vert.spv xfb-replay.vert.spv | --geometry[-capture] source.geom.spv replay.geom.spv]"
            " | --vertex source.vert.spv input.comp.spv");
    const VkShaderModuleCreateInfo control = read_shader_code(argv[1]);
    const VkShaderModuleCreateInfo evaluation = read_shader_code(argv[2]);
    const VkShaderModuleCreateInfo geometry_source = geometry ? read_shader_code(argv[6]) : (VkShaderModuleCreateInfo){ 0 };
    struct vn_tess_geometry replay = { 0 };
    if (geometry)
        check(vn_tess_replay_geometry(&geometry_source, "main", &replay), "geometry-shader");
    struct vn_tess_lowered lowered;
    const VkResult result = vn_tess_lower(&control, "main", &evaluation, "main", patch_control_points,
        geometry ? &replay : NULL, &lowered);
    free((void *)control.pCode);
    free((void *)evaluation.pCode);
    check(result, "lower-pipeline");
    write_shader_code(argv[3], &lowered.control);
    write_shader_code(argv[4], &lowered.evaluation);
    if (argc == 7) {
        const VkShaderModuleCreateInfo source = read_shader_code(argv[5]);
        VkShaderModuleCreateInfo replay;
        check(vn_tess_replay_xfb(&source, lowered.xfb, &replay), "stream-output-vertex-shader");
        write_shader_code(argv[6], &replay);
        free((void *)source.pCode);
        free((void *)replay.pCode);
    }
    if (geometry) {
        require(lowered.topology == replay.topology, "geometry-topology");
        VkShaderModuleCreateInfo marked;
        if (capture_geometry) {
            const VkResult capture = vn_xfb_mark_position(&replay.replay, VK_SHADER_STAGE_GEOMETRY_BIT, "main", &marked);
            require(capture == VK_SUCCESS, "geometry-position-capture");
            write_shader_code(argv[7], &marked);
            free((void *)marked.pCode);
        } else {
            write_shader_code(argv[7], &replay.replay);
        }
        printf(VULKAN_TEST_TAG " geometry-buffers=0x%x invocations=%u patch-id=%d output-distances=0x%x\n",
               replay.xfb_buffers, replay.invocations, replay.patch_id,
               vn_shader_output_distances(&geometry_source, VK_SHADER_STAGE_GEOMETRY_BIT, "main"));
        if (replay.patch_id)
            free((void *)replay.replay.pCode);
        free((void *)geometry_source.pCode);
    }
    free((void *)lowered.control.pCode);
    free((void *)lowered.evaluation.pCode);
    printf(VULKAN_TEST_TAG " topology=%d\n", lowered.topology);
    return 0;
}

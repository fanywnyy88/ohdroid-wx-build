/* SPDX-License-Identifier: GPL-2.0-or-later */
#define VULKAN_TEST_TAG "VENUS_INT64"
#include "vulkan-render-test.h"

#include <stdbool.h>

#ifdef WINETONG_VENUS_LOWER
#include "../vn_int64.h"
#endif

static VkShaderModuleCreateInfo read_shader(const char *input)
{
    FILE *file = fopen(input, "rb");
    require(file && fseek(file, 0, SEEK_END) == 0, "open-input");
    long bytes = ftell(file);
    require(bytes > 0 && bytes % 4 == 0 && fseek(file, 0, SEEK_SET) == 0, "input-size");

    uint32_t *code = malloc(bytes);
    require(code && fread(code, 1, bytes, file) == (size_t)bytes, "read-input");
    require(fclose(file) == 0, "close-input");

    return (VkShaderModuleCreateInfo){
        .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .pCode = code, .codeSize = bytes,
    };
}

#ifdef WINETONG_VENUS_LOWER
static void lower_shader(const char *input, const char *output, bool scalar_layout)
{
    const VkShaderModuleCreateInfo source = read_shader(input);
    VkShaderModuleCreateInfo lowered;
    check(vn_int64_lower(&source, scalar_layout, &lowered, NULL), "lower");
    free((void *)source.pCode);

    FILE *file = fopen(output, "wb");
    require(file && fwrite(lowered.pCode, 1, lowered.codeSize, file) == lowered.codeSize, "write-output");
    require(fclose(file) == 0, "close-output");
    free((void *)lowered.pCode);
}

static void check_inline_chain(const char *input)
{
    const VkDebugUtilsObjectNameInfoEXT suffix = {
        .sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT,
        .pObjectName = "original-suffix",
    };
    VkShaderModuleCreateInfo source = read_shader(input);
    source.pNext = &suffix;
    VkPipelineRobustnessCreateInfoEXT robustness = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_ROBUSTNESS_CREATE_INFO_EXT,
        .pNext = &source,
        .storageBuffers = VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_ROBUST_BUFFER_ACCESS_EXT,
    };
    const VkPipelineShaderStageRequiredSubgroupSizeCreateInfo subgroup = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO,
        .pNext = &robustness,
        .requiredSubgroupSize = 16,
    };
    const VkSpecializationInfo specialization = {0};
    VkPipelineShaderStageCreateInfo stage = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .pNext = &subgroup,
        .stage = VK_SHADER_STAGE_COMPUTE_BIT, .pName = "main", .pSpecializationInfo = &specialization,
    };
    struct vn_int64_stage_rewrite *rewrites = NULL;
    const struct vn_shader_rewrite_options rewrite = { .int64 = true };
    check(vn_shader_rewrite_stage(&stage, rewrite, NULL, &rewrites), "lower-inline-chain");
    require(stage.pNext == &rewrites->subgroup_size && stage.pNext != &subgroup, "copied-subgroup");
    require(rewrites->subgroup_size.requiredSubgroupSize == subgroup.requiredSubgroupSize &&
            rewrites->subgroup_size.pNext == &rewrites->robustness, "subgroup-preserved");
    require(rewrites->robustness.storageBuffers == robustness.storageBuffers &&
            rewrites->robustness.pNext == &rewrites->module, "robustness-preserved");
    require(rewrites->module.pNext == &suffix && vn_int64_inline_module(&stage) == &rewrites->module,
            "suffix-preserved");
    require(subgroup.pNext == &robustness && robustness.pNext == &source && source.pNext == &suffix &&
            stage.pSpecializationInfo == &specialization, "caller-chain-and-specialization");
    struct vn_int64_stage_rewrite *already_lowered = rewrites;
    require(vn_shader_rewrite_stage(&stage, rewrite, NULL, &rewrites) == VK_NOT_READY &&
            rewrites == already_lowered && stage.pNext == &already_lowered->subgroup_size, "unchanged-stage");
    VkPipelineShaderStageCreateInfo second_stage = stage;
    second_stage.pNext = &source;
    check(vn_shader_rewrite_stage(&second_stage, rewrite, NULL, &rewrites), "second-inline-stage");
    require(rewrites != already_lowered && rewrites->next == already_lowered &&
            second_stage.pNext == &rewrites->module && stage.pNext == &already_lowered->subgroup_size,
            "two-live-rewrites");
    vn_int64_free_stage_rewrites(rewrites);
    free((void *)source.pCode);
    puts(VULKAN_TEST_TAG " inline-chain PASS");
}
#endif

enum { CASES = 64, INPUTS = 3, RESULTS = 18 };
enum shader_mode { SHADER_HANDLE, SHADER_INLINE, SHADER_INLINE_LOWER, SHADER_HANDLE_LOWER };
enum specialization_mode { SPEC_NONE, SPEC_DEFAULT, SPEC_OVERRIDE, SPEC_PARTIAL };

struct options {
    int native, address, signed_remainder, external_vectors;
    enum shader_mode shader;
    enum specialization_mode spec;
    bool spec_expressions;
};

struct specialization_values {
    uint64_t delta, signed_value;
    uint32_t seed;
};

static const struct specialization_values default_spec = {
    UINT64_C(0x56781234abcdeff0), (uint64_t)-INT64_C(4294967301), 9,
};
static const struct specialization_values override_spec = {
    UINT64_C(0xc3abd723aabb66cd), (uint64_t)-INT64_C(81985529216486895), 117,
};
static const uint64_t delta = UINT64_C(0x12345678ffffffff);

static struct specialization_values specialization_expressions(struct specialization_values spec,
                                                                bool signed_remainder)
{
    const uint64_t x = spec.delta;
    const uint64_t sign = UINT64_C(0x8000000000000000);
    const uint32_t shift = spec.seed & 63u;
    const uint64_t product = x * UINT64_C(0xf1dac003fffefffd);
    const uint64_t divisor = (x >> 31) | UINT64_C(0x100000000);
    const uint64_t numerator = (product ^ (x << shift)) + UINT64_C(0xff123456cdef0123);
    const uint64_t q = numerator / divisor, r = numerator % divisor;
    spec.delta = x < sign ? (product + r) ^ q : (x + q) ^ (r << 32);

    int64_t signed_value;
    memcpy(&signed_value, &spec.signed_value, sizeof(signed_value));
    const uint32_t low_bits = spec.signed_value;
    int32_t low;
    memcpy(&low, &low_bits, sizeof(low));
    const int64_t modulo_base = INT64_C(16777217);
    int64_t mod = signed_value % modulo_base;
    if (mod < 0 && !signed_remainder)
        mod += modulo_base;
    const uint64_t shifted = signed_value < 0 ? ~(~spec.signed_value >> shift) : spec.signed_value >> shift;
    spec.signed_value = (uint64_t)(signed_value / INT64_C(268435459)) + mod + low - shifted;
    return spec;
}

static uint64_t permute(uint64_t value)
{
    value = (value ^ (value >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
    value = (value ^ (value >> 27)) * UINT64_C(0x94d049bb133111eb);
    return value ^ (value >> 31);
}

static void setup_cases(uint64_t inputs[CASES][INPUTS])
{
    static const uint64_t edges[][2] = {
        { 0, 1 },
        { 0, UINT64_MAX },
        { 1, 1 },
        { UINT32_MAX, 2 },
        { UINT32_MAX, UINT32_MAX },
        { UINT64_C(0x100000000), UINT32_MAX },
        { UINT64_C(0x100000000), 2 },
        { UINT64_C(0x100000000), UINT64_C(0x100000001) },
        { UINT64_C(0x7fffffffffffffff), 3 },
        { UINT64_C(0x8000000000000000), 1 },
        { UINT64_C(0x8000000000000000), UINT64_C(0x8000000000000000) },
        { UINT64_C(0x8000000000000000), (uint64_t)-3 },
        { UINT64_MAX, UINT64_C(0x100000000) },
        { UINT64_MAX, 1 },
        { 17, (uint64_t)-3 },
        { (uint64_t)-17, 3 },
        { (uint64_t)-17, (uint64_t)-3 },
        { 18, (uint64_t)-3 },
        { (uint64_t)-18, 3 },
        { UINT64_C(0x7000000000000001), (uint64_t)-301 },
        { 3, UINT64_C(0x8000000000000001) },
        { UINT64_C(0x7fffffffffffffff), UINT64_C(0x8000000000000000) },
        { UINT64_MAX, UINT64_MAX },
    };
    for (unsigned i = 0; i < CASES; i++) {
        if (i < sizeof(edges) / sizeof(edges[0])) {
            inputs[i][0] = edges[i][0];
            inputs[i][1] = edges[i][1];
        } else {
            uint64_t a = permute(i);
            uint64_t b = (permute(i + CASES) >> ((i * 13) % 64)) | UINT64_C(1);
            inputs[i][0] = a;
            inputs[i][1] = i % 5 == 0 ? a : (i % 3 == 0 ? 0 - b : b);
        }
        inputs[i][2] = i;
    }
}

static void verify(const uint64_t inputs[CASES][INPUTS], const uint64_t *output,
                   int signed_remainder, struct specialization_values spec)
{
    for (unsigned i = 0; i < CASES; i++) {
        const uint64_t a = inputs[i][0], b = inputs[i][1], n = inputs[i][2];
        const uint64_t sign = UINT64_C(0x8000000000000000);
        const uint64_t sa = a ^ sign, sb = b ^ sign;
        const uint64_t arithmetic = sa < sign ? ~(~a >> n) : a >> n;
        const uint64_t flags = (a <= b) + 2 * (a > b) + 4 * (a == b) + 8 * (a != b);
        const uint64_t signed_flags = (sa <= sb) + 2 * (sa > sb) + 4 * (sa >= sb);
        const int neg_a = (a & sign) != 0, neg_b = (b & sign) != 0;
        const uint64_t abs_a = neg_a ? 0 - a : a, abs_b = neg_b ? 0 - b : b;
        const uint64_t abs_q = abs_a / abs_b, abs_r = abs_a % abs_b;
        const uint64_t q = neg_a != neg_b ? 0 - abs_q : abs_q;
        const uint64_t r = neg_a ? 0 - abs_r : abs_r;
        const uint64_t mod = !signed_remainder && abs_r && neg_a != neg_b ? r + b : r;
        const uint64_t expected[RESULTS] = {
            a + b, a - b, a * b, a << n, a >> n, arithmetic, 0 - a, a ^ ((b | ~a) & b),
            sa < sb ? a : b, n + spec.seed - 30 + spec.signed_value, flags | (signed_flags << 32),
            a + delta + spec.delta, n * a, (a & UINT32_MAX) | (b << 32),
            a / b, a % b, q, mod,
        };
        for (unsigned j = 0; j < RESULTS; j++) {
            uint64_t actual = output[i * RESULTS + j];
            if (actual != expected[j]) {
                fprintf(stderr, VULKAN_TEST_TAG " case=%u result=%u got=%016llx expected=%016llx\n",
                        i, j, (unsigned long long)actual, (unsigned long long)expected[j]);
                exit(1);
            }
        }
    }
}

static void run(const char *shader, struct options mode)
{
    const int native = mode.native, address = mode.address, external_vectors = mode.external_vectors;
    const bool inline_shader = mode.shader == SHADER_INLINE || mode.shader == SHADER_INLINE_LOWER;
    const VkApplicationInfo app = {
        .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .apiVersion = inline_shader ? VK_API_VERSION_1_3 : VK_API_VERSION_1_2,
    };
    const VkInstanceCreateInfo instance_info = {
        .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app,
    };
    VkInstance instance;
    check(vkCreateInstance(&instance_info, NULL, &instance), "instance");

    uint32_t count = 0;
    check(vkEnumeratePhysicalDevices(instance, &count, NULL), "count-devices");
    require(count == 1, "select-one-icd");
    VkPhysicalDevice physical;
    check(vkEnumeratePhysicalDevices(instance, &count, &physical), "physical-device");
    VkPhysicalDeviceProperties props;
    VkPhysicalDeviceFeatures supported;
    vkGetPhysicalDeviceProperties(physical, &props);
    vkGetPhysicalDeviceFeatures(physical, &supported);
    require(!native || supported.shaderInt64, "native-int64");

    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, NULL);
    VkQueueFamilyProperties *families = calloc(count, sizeof(*families));
    require(families != NULL, "allocate-queue-properties");
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families);
    uint32_t family = 0;
    while (family < count && !(families[family].queueFlags & VK_QUEUE_COMPUTE_BIT))
        family++;
    free(families);
    require(family < count, "compute-queue");

    const float priority = 1;
    const VkDeviceQueueCreateInfo queue_info = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = family,
        .queueCount = 1, .pQueuePriorities = &priority,
    };
    const VkPhysicalDeviceFeatures features = { .shaderInt64 = native };
    const VkPhysicalDeviceBufferDeviceAddressFeatures address_feature = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES,
        .bufferDeviceAddress = address,
    };
    const VkPhysicalDeviceScalarBlockLayoutFeatures scalar_feature = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SCALAR_BLOCK_LAYOUT_FEATURES,
        .pNext = address ? (void *)&address_feature : NULL,
        .scalarBlockLayout = VK_TRUE,
    };
    const bool scalar_layout = external_vectors && !native;
    const void *chain = scalar_layout ? (const void *)&scalar_feature : (address ? &address_feature : NULL);
    const VkPhysicalDeviceMaintenance5FeaturesKHR maintenance5 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_5_FEATURES_KHR,
        .pNext = (void *)chain, .maintenance5 = VK_TRUE,
    };
    const char *inline_extensions[] = { VK_KHR_MAINTENANCE_5_EXTENSION_NAME };
    const VkDeviceCreateInfo device_info = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1,
        .pQueueCreateInfos = &queue_info, .pEnabledFeatures = &features,
        .pNext = inline_shader ? &maintenance5 : chain,
        .enabledExtensionCount = inline_shader ? 1 : 0,
        .ppEnabledExtensionNames = inline_shader ? inline_extensions : NULL,
    };
    VkDevice device;
    check(vkCreateDevice(physical, &device_info, NULL, &device), "device");
    VkQueue queue;
    vkGetDeviceQueue(device, family, 0, &queue);

    uint64_t inputs[CASES][INPUTS], vector_inputs[CASES][4];
    setup_cases(inputs);
    const void *input_bytes = inputs;
    size_t input_size = sizeof(inputs);
    if (external_vectors) {
        for (unsigned i = 0; i < CASES; i++) {
            memcpy(vector_inputs[i], inputs[i], sizeof(inputs[i]));
            vector_inputs[i][3] = UINT64_C(0xcafe5000cafe0000) + i;
        }
        input_bytes = vector_inputs;
        input_size = sizeof(vector_inputs);
    }
    const VkDeviceSize bytes = input_size + CASES * RESULTS * sizeof(uint64_t);
    VkBufferUsageFlags usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    VkMemoryAllocateFlags alloc_flags = 0;
    if (address) {
        usage |= VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
        alloc_flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
    }
    struct buffer buffer = create_buffer_with_flags(physical, device, bytes, usage, alloc_flags);
    memcpy(buffer.data, input_bytes, input_size);
    memset((uint8_t *)buffer.data + input_size, 0xa5, bytes - input_size);

    const uint64_t uniforms[] = {
        UINT64_C(0x1313131388888888), UINT64_C(0x2424242499999999),
        UINT64_C(0x35353535aaaaaaaa), UINT64_C(0x46464646bbbbbbbb),
    };
    struct buffer uniform_buffer = {0};
    if (external_vectors) {
        uniform_buffer = create_buffer(physical, device, sizeof(uniforms), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
        memcpy(uniform_buffer.data, uniforms, sizeof(uniforms));
    }

    const VkDescriptorSetLayoutBinding bindings[] = {
        { .binding = 0, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
          .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT },
        { .binding = 1, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
          .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT },
    };
    const uint32_t binding_count = external_vectors ? 2 : 1;
    const VkDescriptorSetLayoutCreateInfo layout_info = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = binding_count, .pBindings = bindings,
    };
    VkDescriptorSetLayout layout;
    check(vkCreateDescriptorSetLayout(device, &layout_info, NULL, &layout), "descriptor-layout");
    const VkDescriptorPoolSize pool_sizes[] = {
        { .type = bindings[0].descriptorType, .descriptorCount = 1 },
        { .type = bindings[1].descriptorType, .descriptorCount = 1 },
    };
    const VkDescriptorPoolCreateInfo pool_info = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 1,
        .poolSizeCount = binding_count, .pPoolSizes = pool_sizes,
    };
    VkDescriptorPool pool;
    check(vkCreateDescriptorPool(device, &pool_info, NULL, &pool), "descriptor-pool");
    const VkDescriptorSetAllocateInfo alloc = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = pool,
        .descriptorSetCount = 1, .pSetLayouts = &layout,
    };
    VkDescriptorSet set;
    check(vkAllocateDescriptorSets(device, &alloc, &set), "descriptor-set");
    const VkDescriptorBufferInfo storage = { .buffer = buffer.handle, .range = bytes };
    const VkDescriptorBufferInfo uniform = { .buffer = uniform_buffer.handle, .range = sizeof(uniforms) };
    const VkWriteDescriptorSet writes[] = {
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .descriptorCount = 1,
          .dstBinding = 0, .descriptorType = bindings[0].descriptorType, .pBufferInfo = &storage },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .descriptorCount = 1,
          .dstBinding = 1, .descriptorType = bindings[1].descriptorType, .pBufferInfo = &uniform },
    };
    vkUpdateDescriptorSets(device, binding_count, writes, 0, NULL);

    uint64_t push_data[] = { 0, delta, UINT64_C(0x4321abcdefed1234), UINT64_C(0x1234cafe98765432) };
    if (external_vectors)
        push_data[1] -= push_data[2] + push_data[3] + (uniforms[0] ^ uniforms[2]) + (uniforms[1] ^ uniforms[3]);
    const VkPushConstantRange push = {
        .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT, .offset = 0,
        .size = external_vectors ? sizeof(push_data) : 2 * sizeof(uint64_t),
    };
    if (address) {
        const VkBufferDeviceAddressInfo info = {
            .sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, .buffer = buffer.handle,
        };
        push_data[0] = vkGetBufferDeviceAddress(device, &info);
        require(push_data[0] != 0, "nonzero-device-address");
    }
    const VkPipelineLayoutCreateInfo pipeline_layout_info = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &layout,
        .pushConstantRangeCount = 1, .pPushConstantRanges = &push,
    };
    VkPipelineLayout pipeline_layout;
    check(vkCreatePipelineLayout(device, &pipeline_layout_info, NULL, &pipeline_layout), "pipeline-layout");

    const uint32_t ignored = 0x66779911;
    uint8_t spec_data[28] = {0};
    memcpy(spec_data, &ignored, sizeof(ignored));
    memcpy(spec_data + 5, &override_spec.seed, sizeof(override_spec.seed));
    memcpy(spec_data + 11, &override_spec.delta, sizeof(override_spec.delta));
    memcpy(spec_data + 20, &override_spec.signed_value, sizeof(override_spec.signed_value));
    const VkSpecializationMapEntry spec_entries[] = {
        { 2, 0, sizeof(ignored) },
        { 0, 5, sizeof(override_spec.seed) },
        { 1, 11, sizeof(override_spec.delta) },
        { 5, 20, sizeof(override_spec.signed_value) },
    };
    const VkSpecializationInfo specialization = {
        .mapEntryCount = mode.spec == SPEC_PARTIAL ? 2 : 4,
        .pMapEntries = spec_entries, .dataSize = sizeof(spec_data), .pData = spec_data,
    };
    struct specialization_values expected_spec = {0};
    if (mode.spec != SPEC_NONE) {
        expected_spec = mode.spec == SPEC_OVERRIDE ? override_spec : default_spec;
        if (mode.spec == SPEC_PARTIAL)
            expected_spec.seed = override_spec.seed;
        if (mode.spec_expressions)
            expected_spec = specialization_expressions(expected_spec, mode.signed_remainder);
    }

    VkShaderModuleCreateInfo inline_source = {0};
    VkComputePipelineCreateInfo pipeline_info = {
        .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .layout = pipeline_layout,
        .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                   .stage = VK_SHADER_STAGE_COMPUTE_BIT, .pName = "main",
                   .pSpecializationInfo = mode.spec >= SPEC_OVERRIDE ? &specialization : NULL },
    };
#ifdef WINETONG_VENUS_LOWER
    struct vn_int64_spec_map *module_spec_map = NULL;
    struct vn_int64_stage_rewrite *rewrites = NULL;
#endif
    if (inline_shader) {
        inline_source = read_shader(shader);
        pipeline_info.stage.pNext = &inline_source;
#ifdef WINETONG_VENUS_LOWER
    } else if (mode.shader == SHADER_HANDLE_LOWER) {
        const VkShaderModuleCreateInfo source = read_shader(shader);
        VkShaderModuleCreateInfo lowered;
        check(vn_int64_lower(&source, scalar_layout, &lowered, &module_spec_map), "lower-module");
        check(vkCreateShaderModule(device, &lowered, NULL, &pipeline_info.stage.module), "lowered-module");
        free((void *)lowered.pCode);
        free((void *)source.pCode);
#endif
    } else {
        pipeline_info.stage.module = load_shader(device, shader);
    }
#ifdef WINETONG_VENUS_LOWER
    const struct vn_shader_rewrite_options rewrite = {
        .int64 = true, .scalar_block_layout = scalar_layout,
    };
    if (mode.shader == SHADER_INLINE_LOWER || (module_spec_map && pipeline_info.stage.pSpecializationInfo))
        check(vn_shader_rewrite_stage(&pipeline_info.stage, rewrite, module_spec_map, &rewrites),
              "lower-pipeline-stage");
#endif
    VkPipeline pipeline;
    check(vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &pipeline_info, NULL, &pipeline), "pipeline");
#ifdef WINETONG_VENUS_LOWER
    vn_int64_free_stage_rewrites(rewrites);
    free(module_spec_map);
#endif
    free((void *)inline_source.pCode);
    if (pipeline_info.stage.module)
        vkDestroyShaderModule(device, pipeline_info.stage.module, NULL);

    const VkCommandPoolCreateInfo commands_info = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = family,
    };
    VkCommandPool commands;
    check(vkCreateCommandPool(device, &commands_info, NULL, &commands), "command-pool");
    const VkCommandBufferAllocateInfo cmd_alloc = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = commands,
        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1,
    };
    VkCommandBuffer cmd;
    check(vkAllocateCommandBuffers(device, &cmd_alloc, &cmd), "command-buffer");
    const VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    check(vkBeginCommandBuffer(cmd, &begin), "begin");
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_layout, 0, 1, &set, 0, NULL);
    vkCmdPushConstants(cmd, pipeline_layout, push.stageFlags, push.offset, push.size, push_data);
    vkCmdDispatch(cmd, 1, 1, 1);
    const VkMemoryBarrier barrier = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_HOST_READ_BIT,
    };
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0,
                         1, &barrier, 0, NULL, 0, NULL);
    check(vkEndCommandBuffer(cmd), "end");
    const VkSubmitInfo submit = {
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cmd,
    };
    check(vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE), "submit");
    check(vkQueueWaitIdle(queue), "wait");

    require(!memcmp(input_bytes, buffer.data, input_size), "input-canaries");
    verify(inputs, (const uint64_t *)((const uint8_t *)buffer.data + input_size), mode.signed_remainder,
           expected_spec);
    printf(VULKAN_TEST_TAG " PASS device=%s int64_enabled=%d device_address=%d signed_remainder=%d "
           "scalar_layout=%d external_vectors=%d shader_mode=%d specialization=%d expressions=%d cases=%d results=%d\n",
           props.deviceName, native, address, mode.signed_remainder, scalar_layout, external_vectors,
           mode.shader, mode.spec, mode.spec_expressions, CASES, CASES * RESULTS);

    vkDestroyCommandPool(device, commands, NULL);
    vkDestroyPipeline(device, pipeline, NULL);
    vkDestroyPipelineLayout(device, pipeline_layout, NULL);
    vkDestroyDescriptorPool(device, pool, NULL);
    vkDestroyDescriptorSetLayout(device, layout, NULL);
    if (external_vectors) {
        vkUnmapMemory(device, uniform_buffer.memory);
        vkDestroyBuffer(device, uniform_buffer.handle, NULL);
        vkFreeMemory(device, uniform_buffer.memory, NULL);
    }
    vkUnmapMemory(device, buffer.memory);
    vkDestroyBuffer(device, buffer.handle, NULL);
    vkFreeMemory(device, buffer.memory, NULL);
    vkDestroyDevice(device, NULL);
    vkDestroyInstance(instance, NULL);
}

int main(int argc, char **argv)
{
#ifdef WINETONG_VENUS_LOWER
    if (argc == 3 && !strcmp(argv[1], "--check-inline")) {
        check_inline_chain(argv[2]);
        return 0;
    }
    if (argc == 4 && (!strcmp(argv[1], "--lower") || !strcmp(argv[1], "--lower-scalar-layout"))) {
        lower_shader(argv[2], argv[3], !strcmp(argv[1], "--lower-scalar-layout"));
        return 0;
    }
#endif
    struct options mode = {0};
    int arg = 1;
    if (arg < argc && !strcmp(argv[arg], "--native")) {
        mode.native = 1;
        arg++;
    }
    if (arg < argc && !strcmp(argv[arg], "--address")) {
        mode.address = 1;
        arg++;
    }
    if (arg < argc && !strcmp(argv[arg], "--signed-remainder")) {
        mode.signed_remainder = 1;
        arg++;
    }
    if (arg < argc && !strcmp(argv[arg], "--external-vectors")) {
        mode.external_vectors = 1;
        arg++;
    }
    if (arg < argc && !strcmp(argv[arg], "--spec-default")) {
        mode.spec = SPEC_DEFAULT;
        arg++;
    } else if (arg < argc && !strcmp(argv[arg], "--spec-override")) {
        mode.spec = SPEC_OVERRIDE;
        arg++;
    } else if (arg < argc && !strcmp(argv[arg], "--spec-partial")) {
        mode.spec = SPEC_PARTIAL;
        arg++;
    }
    if (arg < argc && !strcmp(argv[arg], "--spec-expressions")) {
        require(mode.spec != SPEC_NONE, "specialization-values-required");
        mode.spec_expressions = true;
        arg++;
    }
    if (arg < argc && !strcmp(argv[arg], "--inline")) {
        mode.shader = SHADER_INLINE;
        arg++;
    }
#ifdef WINETONG_VENUS_LOWER
    if (arg < argc && !strcmp(argv[arg], "--inline-lower")) {
        mode.shader = SHADER_INLINE_LOWER;
        arg++;
    } else if (arg < argc && !strcmp(argv[arg], "--module-lower")) {
        mode.shader = SHADER_HANDLE_LOWER;
        arg++;
    }
#endif
    require(argc == arg + 1,
            "usage: venus-int64 [--native] [--address] [--signed-remainder] [--external-vectors] "
            "[--spec-default|--spec-override|--spec-partial] [--spec-expressions] "
            "[--inline|--inline-lower|--module-lower] SHADER.spv "
            "or --lower/--lower-scalar-layout SOURCE.spv LOWERED.spv");
    run(argv[arg], mode);
    return 0;
}

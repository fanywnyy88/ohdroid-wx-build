// SPDX-License-Identifier: GPL-2.0-or-later
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <vulkan/vulkan.h>

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef UML_GPU_CHECK_HAP
#include <hilog/log.h>
#include <stdarg.h>

int uml_host_gpu_check(bool desktop_virgl);

static void report(const char *format, ...)
{
    char line[512];
    va_list args;
    va_start(args, format);
    vsnprintf(line, sizeof(line), format, args);
    va_end(args);
    line[strcspn(line, "\n")] = 0;
    OH_LOG_Print(LOG_APP, LOG_INFO, 0x0000, "UmlHostGpu", "%{public}s", line);
}
#else
#define report printf
#endif

static bool has_token(const char *list, const char *name)
{
    if (!list)
        return false;
    size_t length = strlen(name);
    for (const char *token = list; (token = strstr(token, name)); token += length) {
        if ((token == list || token[-1] == ' ') && (token[length] == ' ' || !token[length]))
            return true;
    }
    return false;
}

#ifdef UML_GPU_CHECK_VIRGL
int uml_virgl_check(EGLDisplay display, bool gles);
#endif

static bool probe_desktop_gl(EGLDisplay display)
{
    typedef EGLBoolean (*QueryGl)(void);
    QueryGl query = (QueryGl)eglGetProcAddress("OH_Graphics_QueryGL");
    report("DESKTOP_GL query=%d\n", query ? (int)query() : -1);
    if (!eglBindAPI(EGL_OPENGL_API)) {
        report("DESKTOP_GL bind_error=0x%x\n", eglGetError());
        return false;
    }
    const EGLint config_attributes[] = {
        EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT, EGL_NONE
    };
    EGLConfig config;
    EGLint count = 0;
    if (!eglChooseConfig(display, config_attributes, &config, 1, &count) || !count) {
        report("DESKTOP_GL no_pbuffer_config error=0x%x\n", eglGetError());
        return false;
    }
    const EGLint surface_attributes[] = {EGL_WIDTH, 8, EGL_HEIGHT, 8, EGL_NONE};
    EGLSurface surface = eglCreatePbufferSurface(display, config, surface_attributes);
    if (surface == EGL_NO_SURFACE) {
        report("DESKTOP_GL pbuffer_error=0x%x\n", eglGetError());
        return false;
    }
    bool current = false;
    const EGLint versions[][2] = {{4, 6}, {4, 2}, {3, 0}};
    for (size_t i = 0; i < sizeof(versions) / sizeof(versions[0]); ++i) {
        EGLint major = versions[i][0], minor = versions[i][1];
        const EGLint context_attributes[] = {
            EGL_CONTEXT_MAJOR_VERSION, major, EGL_CONTEXT_MINOR_VERSION, minor, EGL_NONE
        };
        EGLContext context = eglCreateContext(display, config, EGL_NO_CONTEXT, context_attributes);
        if (context == EGL_NO_CONTEXT) {
            report("DESKTOP_GL requested=%d.%d create_error=0x%x\n", major, minor, eglGetError());
            continue;
        }
        if (eglMakeCurrent(display, surface, surface, context)) {
            current = true;
            PFNGLGETSTRINGPROC get_string = (PFNGLGETSTRINGPROC)eglGetProcAddress("glGetString");
            PFNGLGETSTRINGIPROC get_string_i = (PFNGLGETSTRINGIPROC)eglGetProcAddress("glGetStringi");
            PFNGLGETINTEGERVPROC get_integer = (PFNGLGETINTEGERVPROC)eglGetProcAddress("glGetIntegerv");
            GLint extensions = 0;
            bool storage = false;
            if (get_string_i && get_integer) {
                get_integer(GL_NUM_EXTENSIONS, &extensions);
                for (GLint index = 0; index < extensions; ++index) {
                    const char *name = (const char *)get_string_i(GL_EXTENSIONS, (GLuint)index);
                    if (name && !strcmp(name, "GL_ARB_buffer_storage"))
                        storage = true;
                }
            }
            report("DESKTOP_GL requested=%d.%d arb_buffer_storage=%d version=%s renderer=%s\n",
                major, minor, storage, get_string ? (const char *)get_string(GL_VERSION) : "unavailable",
                get_string ? (const char *)get_string(GL_RENDERER) : "unavailable");
            eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        } else {
            report("DESKTOP_GL requested=%d.%d current_error=0x%x\n", major, minor, eglGetError());
        }
        eglDestroyContext(display, context);
    }
    eglDestroySurface(display, surface);
    return current;
}

static bool use_texture(GLuint framebuffer, GLuint texture)
{
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
    return glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE && glGetError() == GL_NO_ERROR;
}

static unsigned check_shared_frames(EGLDisplay display, EGLSurface surface, EGLContext producer, EGLContext consumer)
{
    GLuint texture, write_target, read_target;
    if (!eglMakeCurrent(display, surface, surface, producer))
        return 0;
    report("GLES renderer=%s version=%s\n", glGetString(GL_RENDERER), glGetString(GL_VERSION));
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, 8, 8);
    glGenFramebuffers(1, &write_target);
    if (!use_texture(write_target, texture) || !eglMakeCurrent(display, surface, surface, consumer))
        return 0;
    glGenFramebuffers(1, &read_target);
    if (!use_texture(read_target, texture))
        return 0;
    unsigned frame;
    for (frame = 0; frame < 16; ++frame) {
        const GLubyte expected[] = {(GLubyte)(17 * frame), (GLubyte)(255 - 17 * frame), 97, 255};
        GLubyte pixel[4] = {0};
        if (!eglMakeCurrent(display, surface, surface, producer))
            break;
        glClearColor(expected[0] / 255.0f, expected[1] / 255.0f, expected[2] / 255.0f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        GLsync sync = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
        glFlush();
        if (!sync)
            break;
        if (!eglMakeCurrent(display, surface, surface, consumer)) {
            glDeleteSync(sync);
            break;
        }
        GLenum wait = glClientWaitSync(sync, 0, 1000000000ULL);
        glDeleteSync(sync);
        if (wait != GL_ALREADY_SIGNALED && wait != GL_CONDITION_SATISFIED) {
            report("GLES fence_wait=0x%x frame=%u\n", wait, frame);
            break;
        }
        glReadPixels(4, 4, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
        if (glGetError() != GL_NO_ERROR || memcmp(pixel, expected, sizeof(pixel))) {
            report("GLES unexpected_pixel frame=%u rgba=%u,%u,%u,%u\n",
                frame, pixel[0], pixel[1], pixel[2], pixel[3]);
            break;
        }
    }
    return frame;
}

static bool probe_egl(bool desktop_virgl)
{
    EGLDisplay display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    EGLint major = 0, minor = 0;
    if (display == EGL_NO_DISPLAY || !eglInitialize(display, &major, &minor)) {
        report("EGL init_error=0x%x\n", eglGetError());
        return false;
    }
    const char *extensions = eglQueryString(display, EGL_EXTENSIONS);
    report("EGL version=%d.%d vendor=%s apis=%s\n", major, minor,
        eglQueryString(display, EGL_VENDOR), eglQueryString(display, EGL_CLIENT_APIS));
    report("EGL surfaceless=%d native_fence_fd=%d dma_buf_import=%d\n",
        has_token(extensions, "EGL_KHR_surfaceless_context"),
        has_token(extensions, "EGL_ANDROID_native_fence_sync"),
        has_token(extensions, "EGL_EXT_image_dma_buf_import"));

    unsigned frames = 0;
    const EGLint config_attributes[] = {
        EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_NONE
    };
    const EGLint surface_attributes[] = {EGL_WIDTH, 8, EGL_HEIGHT, 8, EGL_NONE};
    const EGLint context_attributes[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
    EGLConfig config;
    EGLint count = 0;
    if (eglBindAPI(EGL_OPENGL_ES_API) &&
        eglChooseConfig(display, config_attributes, &config, 1, &count) && count) {
        EGLSurface surface = eglCreatePbufferSurface(display, config, surface_attributes);
        EGLContext producer = eglCreateContext(display, config, EGL_NO_CONTEXT, context_attributes);
        EGLContext consumer = producer == EGL_NO_CONTEXT ? EGL_NO_CONTEXT :
            eglCreateContext(display, config, producer, context_attributes);
        if (surface != EGL_NO_SURFACE && consumer != EGL_NO_CONTEXT) {
            if (eglMakeCurrent(display, surface, surface, consumer)) {
                const char *gl_extensions = (const char *)glGetString(GL_EXTENSIONS);
                report("GLES external_buffer=%d memory_object_fd=%d egl_image=%d\n",
                    has_token(gl_extensions, "GL_EXT_external_buffer"),
                    has_token(gl_extensions, "GL_EXT_memory_object_fd"),
                    has_token(gl_extensions, "GL_OES_EGL_image"));
            }
            frames = check_shared_frames(display, surface, producer, consumer);
        } else {
            report("GLES context_or_pbuffer_error=0x%x\n", eglGetError());
        }
        eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        if (consumer != EGL_NO_CONTEXT)
            eglDestroyContext(display, consumer);
        if (producer != EGL_NO_CONTEXT)
            eglDestroyContext(display, producer);
        if (surface != EGL_NO_SURFACE)
            eglDestroySurface(display, surface);
    } else {
        report("GLES no_pbuffer_config error=0x%x\n", eglGetError());
    }
    report("GLES_SHARED_FENCED_FRAMES=%u\n", frames);
    const bool desktop = probe_desktop_gl(display);
    bool passed = frames == 16;
#ifdef UML_GPU_CHECK_VIRGL
    const int virgl_status = (desktop_virgl && !desktop) ? 1 : uml_virgl_check(display, !desktop_virgl);
    passed = passed && !virgl_status;
#else
    (void)desktop;
    (void)desktop_virgl;
#endif
    eglTerminate(display);
    return passed;
}

static bool has_extension(const VkExtensionProperties *extensions, uint32_t count, const char *name)
{
    for (uint32_t i = 0; i < count; ++i) {
        if (!strcmp(extensions[i].extensionName, name))
            return true;
    }
    return false;
}

static void probe_vulkan_packed_formats(VkPhysicalDevice device, bool has_4444)
{
    VkPhysicalDevice4444FormatsFeaturesEXT packed = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_4444_FORMATS_FEATURES_EXT};
    if (has_4444) {
        VkPhysicalDeviceFeatures2 features = {
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &packed};
        vkGetPhysicalDeviceFeatures2(device, &features);
    }
    report("VULKAN_RGBA4 extension=%d formatA4R4G4B4=%u formatA4B4G4R4=%u\n",
        has_4444, packed.formatA4R4G4B4, packed.formatA4B4G4R4);

    const VkFormat formats[] = {VK_FORMAT_A4R4G4B4_UNORM_PACK16, VK_FORMAT_B4G4R4A4_UNORM_PACK16,
        VK_FORMAT_R4G4B4A4_UNORM_PACK16, VK_FORMAT_R8G8B8A8_UNORM};
    const VkImageUsageFlags usage = VK_IMAGE_USAGE_SAMPLED_BIT |
        VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    for (size_t i = 0; i < sizeof(formats) / sizeof(formats[0]); ++i) {
        VkFormatProperties format;
        vkGetPhysicalDeviceFormatProperties(device, formats[i], &format);
        VkImageFormatProperties image = {0};
        const VkResult result = vkGetPhysicalDeviceImageFormatProperties(device, formats[i],
            VK_IMAGE_TYPE_3D, VK_IMAGE_TILING_OPTIMAL, usage, 0, &image);
        report("VULKAN_RGBA4 format=%d features=0x%x volume=%d depth=%u mips=%u\n",
            formats[i], format.optimalTilingFeatures, result, image.maxExtent.depth, image.maxMipLevels);
    }
}

static void probe_vulkan_performance_counters(VkInstance instance, VkPhysicalDevice device)
{
    PFN_vkEnumeratePhysicalDeviceQueueFamilyPerformanceQueryCountersKHR enumerate =
        (PFN_vkEnumeratePhysicalDeviceQueueFamilyPerformanceQueryCountersKHR)vkGetInstanceProcAddr(
            instance, "vkEnumeratePhysicalDeviceQueueFamilyPerformanceQueryCountersKHR");
    if (!enumerate) {
        report("VULKAN_PERFORMANCE_QUERY missing_entrypoint\n");
        return;
    }
    uint32_t families = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(device, &families, NULL);
    for (uint32_t family = 0; family < families; ++family) {
        uint32_t count = 0;
        VkResult result = enumerate(device, family, &count, NULL, NULL);
        report("VULKAN_PERFORMANCE_COUNTERS family=%u count=%u result=%d\n", family, count, result);
    }
}

static void probe_vulkan_query_capabilities(VkInstance instance, VkPhysicalDevice device,
                                           const VkExtensionProperties *extensions, uint32_t count)
{
    const bool has_generated = has_extension(extensions, count, VK_EXT_PRIMITIVES_GENERATED_QUERY_EXTENSION_NAME);
    const bool has_performance = has_extension(extensions, count, VK_KHR_PERFORMANCE_QUERY_EXTENSION_NAME);
    const bool has_feedback = has_extension(extensions, count, VK_EXT_TRANSFORM_FEEDBACK_EXTENSION_NAME);
    VkPhysicalDevicePrimitivesGeneratedQueryFeaturesEXT generated = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRIMITIVES_GENERATED_QUERY_FEATURES_EXT};
    VkPhysicalDevicePerformanceQueryFeaturesKHR performance = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PERFORMANCE_QUERY_FEATURES_KHR,
        .pNext = has_generated ? &generated : NULL};
    if (has_generated || has_performance) {
        VkPhysicalDeviceFeatures2 features = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
            .pNext = has_performance ? (void *)&performance : (void *)&generated};
        vkGetPhysicalDeviceFeatures2(device, &features);
    }
    VkPhysicalDeviceTransformFeedbackPropertiesEXT feedback = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TRANSFORM_FEEDBACK_PROPERTIES_EXT};
    if (has_feedback) {
        VkPhysicalDeviceProperties2 properties = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,
            .pNext = &feedback};
        vkGetPhysicalDeviceProperties2(device, &properties);
    }
    report("VULKAN_GENERATED_QUERY extension=%d query=%u discard=%u nonzero_stream=%u\n",
        has_generated, generated.primitivesGeneratedQuery, generated.primitivesGeneratedQueryWithRasterizerDiscard,
        generated.primitivesGeneratedQueryWithNonZeroStreams);
    report("VULKAN_XFB_QUERY extension=%d query=%u max_streams=%u\n",
        has_feedback, feedback.transformFeedbackQueries, feedback.maxTransformFeedbackStreams);
    report("VULKAN_PERFORMANCE_QUERY extension=%d pools=%u multiple_pools=%u\n",
        has_performance, performance.performanceCounterQueryPools, performance.performanceCounterMultipleQueryPools);
    if (performance.performanceCounterQueryPools)
        probe_vulkan_performance_counters(instance, device);
}

static void probe_vulkan_device(VkInstance instance, VkPhysicalDevice device)
{
    VkPhysicalDeviceProperties properties;
    vkGetPhysicalDeviceProperties(device, &properties);
    report("VULKAN gpu=%s type=%u api=%u.%u.%u\n", properties.deviceName, properties.deviceType,
        VK_VERSION_MAJOR(properties.apiVersion), VK_VERSION_MINOR(properties.apiVersion),
        VK_VERSION_PATCH(properties.apiVersion));
    report("VULKAN_DEVICE vendor=0x%x device=0x%x driver=0x%x\n",
        properties.vendorID, properties.deviceID, properties.driverVersion);
    VkPhysicalDeviceFeatures features;
    vkGetPhysicalDeviceFeatures(device, &features);
    report("VULKAN_CORE_FEATURES multiViewport=%u maxViewports=%u textureCompressionBC=%u\n",
        features.multiViewport, properties.limits.maxViewports, features.textureCompressionBC);
    report("VULKAN_D3D11_CORE dualSrcBlend=%u logicOp=%u vertexPipelineStoresAndAtomics=%u\n",
        features.dualSrcBlend, features.logicOp, features.vertexPipelineStoresAndAtomics);
    report("VULKAN_OUTPUT_MERGER maxColorAttachments=%u independentBlend=%u fragmentStoresAndAtomics=%u\n",
        properties.limits.maxColorAttachments, features.independentBlend, features.fragmentStoresAndAtomics);
    report("VULKAN_TESSELLATION_CORE tessellationShader=%u pipelineStatisticsQuery=%u\n",
        features.tessellationShader, features.pipelineStatisticsQuery);
    report("VULKAN_DXVK31_CORE shaderInt64=%u maxPushConstantsSize=%u\n",
        features.shaderInt64, properties.limits.maxPushConstantsSize);
    const struct {
        unsigned version;
        VkFormat format;
    } bc_formats[] = {{1, VK_FORMAT_BC1_RGBA_UNORM_BLOCK}, {3, VK_FORMAT_BC3_UNORM_BLOCK},
        {7, VK_FORMAT_BC7_UNORM_BLOCK}};
    for (size_t i = 0; i < sizeof(bc_formats) / sizeof(bc_formats[0]); ++i) {
        VkImageFormatProperties image;
        const VkResult result = vkGetPhysicalDeviceImageFormatProperties(device, bc_formats[i].format,
            VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
            0, &image);
        report("VULKAN_BC_FORMAT BC%u sampled_transfer_dst=%d\n", bc_formats[i].version, result);
    }
    uint32_t count = 0;
    if (vkEnumerateDeviceExtensionProperties(device, NULL, &count, NULL) != VK_SUCCESS || !count)
        return;
    VkExtensionProperties *extensions = calloc(count, sizeof(*extensions));
    if (!extensions)
        return;
    if (vkEnumerateDeviceExtensionProperties(device, NULL, &count, extensions) == VK_SUCCESS) {
        probe_vulkan_query_capabilities(instance, device, extensions, count);
        const char *names[] = {"VK_KHR_external_memory_fd", "VK_EXT_external_memory_dma_buf",
            "VK_EXT_external_memory_host", "VK_KHR_external_fence_fd", "VK_KHR_external_semaphore_fd",
            "VK_EXT_image_drm_format_modifier", "VK_EXT_queue_family_foreign",
            "VK_OHOS_external_memory", "VK_OHOS_native_buffer", "VK_KHR_load_store_op_none",
            "VK_EXT_load_store_op_none", "VK_KHR_maintenance5", "VK_KHR_maintenance6",
            "VK_KHR_dynamic_rendering_local_read", "VK_EXT_attachment_feedback_loop_layout",
            "VK_EXT_rasterization_order_attachment_access", "VK_ARM_rasterization_order_attachment_access",
            "VK_EXT_shader_tile_image", "VK_EXT_fragment_shader_interlock"};
        for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); ++i)
            report("VULKAN_EXTENSION %s=%d\n", names[i], has_extension(extensions, count, names[i]));
        probe_vulkan_packed_formats(device, has_extension(extensions, count, VK_EXT_4444_FORMATS_EXTENSION_NAME));
        const bool has_feedback = has_extension(extensions, count, VK_EXT_TRANSFORM_FEEDBACK_EXTENSION_NAME);
        VkPhysicalDeviceTransformFeedbackFeaturesEXT feedback = {
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TRANSFORM_FEEDBACK_FEATURES_EXT};
        if (has_feedback) {
            VkPhysicalDeviceFeatures2 features2 = {
                .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &feedback};
            vkGetPhysicalDeviceFeatures2(device, &features2);
        }
        report("VULKAN_D3D11_EXT transformFeedbackExtension=%d transformFeedback=%u geometryStreams=%u\n",
            has_feedback, feedback.transformFeedback, feedback.geometryStreams);
        VkPhysicalDeviceFragmentShaderInterlockFeaturesEXT interlock = {
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_SHADER_INTERLOCK_FEATURES_EXT};
        VkPhysicalDeviceRasterizationOrderAttachmentAccessFeaturesEXT ordered = {
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RASTERIZATION_ORDER_ATTACHMENT_ACCESS_FEATURES_EXT};
        VkPhysicalDeviceShaderTileImageFeaturesEXT tile = {
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_TILE_IMAGE_FEATURES_EXT};
        VkPhysicalDeviceFeatures2 output_merger = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
        if (has_extension(extensions, count, VK_EXT_FRAGMENT_SHADER_INTERLOCK_EXTENSION_NAME)) {
            interlock.pNext = output_merger.pNext;
            output_merger.pNext = &interlock;
        }
        if (has_extension(extensions, count, VK_EXT_RASTERIZATION_ORDER_ATTACHMENT_ACCESS_EXTENSION_NAME) ||
            has_extension(extensions, count, VK_ARM_RASTERIZATION_ORDER_ATTACHMENT_ACCESS_EXTENSION_NAME)) {
            ordered.pNext = output_merger.pNext;
            output_merger.pNext = &ordered;
        }
        if (has_extension(extensions, count, VK_EXT_SHADER_TILE_IMAGE_EXTENSION_NAME)) {
            tile.pNext = output_merger.pNext;
            output_merger.pNext = &tile;
        }
        if (output_merger.pNext)
            vkGetPhysicalDeviceFeatures2(device, &output_merger);
        report("VULKAN_ORDERED_COLOR attachment=%u tileImage=%u pixelInterlock=%u sampleInterlock=%u\n",
            ordered.rasterizationOrderColorAttachmentAccess, tile.shaderTileImageColorReadAccess,
            interlock.fragmentShaderPixelInterlock, interlock.fragmentShaderSampleInterlock);
    }
    free(extensions);
}

static void probe_vulkan(void)
{
    const VkApplicationInfo app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .pApplicationName = "UML host GPU check", .apiVersion = VK_API_VERSION_1_1};
    const VkInstanceCreateInfo create = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
        .pApplicationInfo = &app};
    VkInstance instance;
    VkResult result = vkCreateInstance(&create, NULL, &instance);
    if (result != VK_SUCCESS) {
        report("VULKAN instance_error=%d\n", result);
        return;
    }
    uint32_t count = 0;
    result = vkEnumeratePhysicalDevices(instance, &count, NULL);
    report("VULKAN devices=%u enumerate_result=%d\n", count, result);
    VkPhysicalDevice *devices = result == VK_SUCCESS && count ? calloc(count, sizeof(*devices)) : NULL;
    if (devices && vkEnumeratePhysicalDevices(instance, &count, devices) == VK_SUCCESS) {
        for (uint32_t i = 0; i < count; ++i)
            probe_vulkan_device(instance, devices[i]);
    }
    free(devices);
    vkDestroyInstance(instance, NULL);
}

#ifdef UML_GPU_CHECK_HAP
int uml_host_gpu_check(bool desktop_virgl)
#else
int main(void)
#endif
{
#ifndef UML_GPU_CHECK_HAP
    setvbuf(stdout, NULL, _IOLBF, 0);
    const bool desktop_virgl = false;
#endif
    bool gles_pass = probe_egl(desktop_virgl);
    probe_vulkan();
    return gles_pass ? EXIT_SUCCESS : EXIT_FAILURE;
}

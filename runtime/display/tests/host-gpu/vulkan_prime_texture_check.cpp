// SPDX-License-Identifier: GPL-2.0-or-later
#include "vulkan_native_buffer_check.h"
#include "../../vulkan_blob_scanout.hpp"

#include <new>

struct uml_prime_texture_probe {
    uml::ohos::VulkanBlobScanout renderer;
    std::unique_ptr<uml::ohos::VulkanBlobScanout::PrimeTexture> texture;
};

struct uml_prime_texture_probe *uml_prime_texture_probe_create(OH_NativeBuffer *source, uint64_t bytes,
    uint32_t width, uint32_t height, uint32_t stride, OH_NativeBuffer **image)
{
    std::unique_ptr<uml_prime_texture_probe> probe(new (std::nothrow) uml_prime_texture_probe);
    if (!probe)
        return nullptr;
    probe->texture = probe->renderer.createPrimeTexture(source, {width, height}, {bytes, stride, 0}, true);
    if (!probe->texture)
        return nullptr;
    *image = probe->texture->image();
    return probe.release();
}

bool uml_prime_texture_probe_copy(struct uml_prime_texture_probe *probe, int producer, int reader, int *ready)
{
    using uml::platform::UniqueDescriptor;
    UniqueDescriptor complete;
    if (!probe->texture->copy(UniqueDescriptor(producer), UniqueDescriptor(reader), complete))
        return false;
    *ready = complete.release();
    return true;
}

void uml_prime_texture_probe_destroy(struct uml_prime_texture_probe *probe)
{
    delete probe;
}

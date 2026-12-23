/* SPDX-License-Identifier: MIT */
#include "vn_viewport.h"

#include <string.h>

#include "compiler/spirv/spirv.h"

_Static_assert(sizeof(struct vn_viewport_transform) == 48, "std140 viewport transform");

static void
viewport_axis(float origin, float size, float low, float high, float *clip_range)
{
   const float first = 2.0f * (low - origin) / size - 1.0f;
   const float second = 2.0f * (high - origin) / size - 1.0f;
   const float min = first < second ? first : second;
   const float max = first > second ? first : second;
   clip_range[0] = min > -1.0f ? min : -1.0f;
   clip_range[1] = max < 1.0f ? max : 1.0f;
}

bool
vn_viewport_build_table(struct vn_viewport_table *table, const VkViewport *host,
                        uint32_t count, const VkViewport *views, const VkRect2D *scissors)
{
   if (!count || count > MESA_VK_MAX_VIEWPORTS || host->width <= 0 || host->height <= 0 ||
       host->minDepth != 0 || host->maxDepth != 1)
      return false;

   memset(table, 0, sizeof(*table));
   for (uint32_t i = 0; i < count; ++i) {
      const VkViewport *view = &views[i];
      const VkRect2D *scissor = &scissors[i];
      struct vn_viewport_transform *transform = &table->views[i];
      if (view->width <= 0 || view->height == 0 ||
          !scissor->extent.width || !scissor->extent.height)
         continue;

      transform->xy[0] = view->width / host->width;
      transform->xy[1] = view->height / host->height;
      transform->xy[2] = (2.0f * (view->x - host->x) + view->width) / host->width - 1.0f;
      transform->xy[3] = (2.0f * (view->y - host->y) + view->height) / host->height - 1.0f;
      viewport_axis(view->x, view->width, scissor->offset.x,
                    (float)scissor->offset.x + scissor->extent.width, &transform->clip[0]);
      viewport_axis(view->y, view->height, scissor->offset.y,
                    (float)scissor->offset.y + scissor->extent.height, &transform->clip[2]);
      transform->depth[0] = view->maxDepth - view->minDepth;
      transform->depth[1] = view->minDepth;
      transform->depth[2] = transform->clip[0] < transform->clip[1] &&
                            transform->clip[2] < transform->clip[3];
   }
   return true;
}

bool
vn_viewport_uses_default(const VkShaderModuleCreateInfo *module)
{
   const uint32_t *code = module->pCode;
   const size_t count = module->codeSize / sizeof(*code);
   if (!code || module->codeSize % sizeof(*code) || count < 5 || code[0] != SpvMagicNumber)
      return false;

   for (size_t i = 5; i < count;) {
      const uint32_t *op = code + i;
      const uint32_t words = *op >> SpvWordCountShift;
      if (!words || words > count - i)
         return false;

      const SpvOp opcode = *op & SpvOpCodeMask;
      if (opcode == SpvOpFunction)
         return true;
      if (opcode == SpvOpDecorate && words == 4 &&
          op[2] == SpvDecorationBuiltIn && op[3] == SpvBuiltInViewportIndex)
         return false;
      if (opcode == SpvOpMemberDecorate && words == 5 &&
          op[3] == SpvDecorationBuiltIn && op[4] == SpvBuiltInViewportIndex)
         return false;
      i += words;
   }
   return false;
}

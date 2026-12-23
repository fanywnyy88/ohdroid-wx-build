/* SPDX-License-Identifier: MIT */
#include "vn_compute_statistics.h"

#include <stdbool.h>
#include <string.h>
#include "compiler/spirv/spirv.h"

static uint32_t
constant_value(const uint32_t *start, const uint32_t *end, uint32_t id,
               const VkSpecializationInfo *spec)
{
   uint32_t value = 0, spec_id = 0;
   bool specialized = false, decorated = false;
   for (const uint32_t *w = start; w < end; w += w[0] >> 16) {
      const uint32_t count = w[0] >> 16;
      const SpvOp op = w[0] & 0xffff;
      if (count == 4 && (op == SpvOpConstant || op == SpvOpSpecConstant) && w[2] == id) {
         value = w[3];
         specialized = op == SpvOpSpecConstant;
      }
      if (count == 4 && op == SpvOpDecorate && w[1] == id && w[2] == SpvDecorationSpecId) {
         spec_id = w[3];
         decorated = true;
      }
   }

   if (!specialized || !decorated || !spec)
      return value;
   for (uint32_t i = 0; i < spec->mapEntryCount; i++) {
      const VkSpecializationMapEntry *entry = &spec->pMapEntries[i];
      if (entry->constantID != spec_id)
         continue;
      if (entry->size != sizeof(value) || entry->offset > spec->dataSize ||
          entry->size > spec->dataSize - entry->offset)
         return 0;
      memcpy(&value, (const char *)spec->pData + entry->offset, sizeof(value));
      break;
   }
   return value;
}

uint32_t
vn_compute_local_invocations(const uint32_t *code, size_t size,
                             const char *entry, const VkSpecializationInfo *spec)
{
   if (!code || !entry || size < 5 * sizeof(*code) || size % sizeof(*code) ||
       code[0] != SpvMagicNumber)
      return 0;

   const uint32_t *start = code + 5;
   const uint32_t *end = code + size / sizeof(*code);
   uint32_t function = 0, builtin = 0;
   const size_t name_size = strlen(entry) + 1;
   for (const uint32_t *w = start; w < end; w += w[0] >> 16) {
      const uint32_t count = w[0] >> 16;
      const SpvOp op = w[0] & 0xffff;
      if (!count || count > end - w)
         return 0;
      if (op == SpvOpEntryPoint && count >= 4 && w[1] == SpvExecutionModelGLCompute &&
          name_size <= (count - 3) * sizeof(*w) && !memcmp(w + 3, entry, name_size))
         function = w[2];
      if (op == SpvOpDecorate && count == 4 && w[2] == SpvDecorationBuiltIn &&
          w[3] == SpvBuiltInWorkgroupSize) {
         if (builtin && builtin != w[1])
            return 0;
         builtin = w[1];
      }
   }
   if (!function)
      return 0;

   const uint32_t *size_words = NULL;
   bool uses_ids = false;
   for (const uint32_t *w = start; w < end; w += w[0] >> 16) {
      const uint32_t count = w[0] >> 16;
      const SpvOp op = w[0] & 0xffff;
      if (count != 6)
         continue;
      if (builtin) {
         if ((op == SpvOpConstantComposite || op == SpvOpSpecConstantComposite) && w[2] == builtin) {
            size_words = w + 3;
            uses_ids = true;
            break;
         }
      } else if (w[1] == function &&
                 ((op == SpvOpExecutionMode && w[2] == SpvExecutionModeLocalSize) ||
                  (op == SpvOpExecutionModeId && w[2] == SpvExecutionModeLocalSizeId))) {
         size_words = w + 3;
         uses_ids = op == SpvOpExecutionModeId;
         break;
      }
   }
   if (!size_words)
      return 0;

   uint32_t invocation_count = 1;
   for (unsigned i = 0; i < 3; i++) {
      const uint32_t dimension = uses_ids ? constant_value(start, end, size_words[i], spec) : size_words[i];
      if (!dimension || dimension > UINT32_MAX / invocation_count)
         return 0;
      invocation_count *= dimension;
   }
   return invocation_count;
}

uint32_t
vn_geometry_invocations(const uint32_t *code, size_t size, const char *entry)
{
   if (!code || !entry || size < 5 * sizeof(*code) || size % sizeof(*code) ||
       code[0] != SpvMagicNumber)
      return 0;

   const uint32_t *start = code + 5;
   const uint32_t *end = code + size / sizeof(*code);
   const size_t name_size = strlen(entry) + 1;
   uint32_t function = 0;
   for (const uint32_t *w = start; w < end; w += w[0] >> SpvWordCountShift) {
      const uint32_t words = w[0] >> SpvWordCountShift;
      if (!words || words > end - w)
         return 0;
      if ((w[0] & SpvOpCodeMask) == SpvOpEntryPoint && words >= 4 &&
          w[1] == SpvExecutionModelGeometry && name_size <= (words - 3) * sizeof(*w) &&
          !memcmp(w + 3, entry, name_size))
         function = w[2];
   }
   if (!function)
      return 0;

   for (const uint32_t *w = start; w < end; w += w[0] >> SpvWordCountShift) {
      const uint32_t words = w[0] >> SpvWordCountShift;
      if ((w[0] & SpvOpCodeMask) == SpvOpExecutionMode && words == 4 &&
          w[1] == function && w[2] == SpvExecutionModeInvocations)
         return w[3];
   }
   return 1;
}

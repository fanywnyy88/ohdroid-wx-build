/* SPDX-License-Identifier: MIT */
#include "vn_tess_isoline.h"

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include "compiler/spirv/spirv.h"

enum { SPIRV_HEADER_WORDS = 5 };

struct isoline_info {
   uint32_t entry_point;
   uint32_t inner;
   SpvExecutionMode domain;
};

static bool
scan_module(const VkShaderModuleCreateInfo *source, SpvExecutionModel model,
            struct isoline_info *info)
{
   const uint32_t *code = source->pCode;
   const size_t count = source->codeSize / sizeof(*code);
   if (source->codeSize % sizeof(*code) || count < SPIRV_HEADER_WORDS ||
       code[0] != SpvMagicNumber)
      return false;

   info->domain = SpvExecutionModeMax;
   for (size_t i = SPIRV_HEADER_WORDS; i < count;) {
      const uint32_t *op = code + i;
      const uint32_t words = op[0] >> SpvWordCountShift;
      if (!words || words > count - i)
         return false;
      switch (op[0] & SpvOpCodeMask) {
      case SpvOpEntryPoint:
         if (words < 4 || op[1] != model || info->entry_point)
            return false;
         info->entry_point = op[2];
         break;
      case SpvOpExecutionMode:
         if (words == 3 && op[1] == info->entry_point &&
             (op[2] == SpvExecutionModeIsolines || op[2] == SpvExecutionModeTriangles ||
              op[2] == SpvExecutionModeQuads)) {
            if (info->domain != SpvExecutionModeMax && info->domain != op[2])
               return false;
            info->domain = op[2];
         }
         break;
      case SpvOpDecorate:
         if (model == SpvExecutionModelTessellationControl && words == 4 &&
             op[2] == SpvDecorationBuiltIn && op[3] == SpvBuiltInTessLevelInner) {
            if (info->inner)
               return false;
            info->inner = op[1];
         }
         break;
      default:
         break;
      }
      i += words;
   }
   return info->entry_point != 0;
}

bool
vn_tess_isoline_evaluation(const VkShaderModuleCreateInfo *source)
{
   struct isoline_info info = { 0 };
   return scan_module(source, SpvExecutionModelTessellationEvaluation, &info) &&
          info.domain == SpvExecutionModeIsolines;
}

/*
 * Only the variable declaration, its direct annotations, and its entry-point
 * interface may mention the id. For all other instructions conservatively
 * treat a matching literal as a possible reference too.
 */
static bool
find_removals(const uint32_t *code, size_t count, uint32_t inner,
              size_t *interface, size_t *removed_words)
{
   bool declared = false;
   for (size_t i = SPIRV_HEADER_WORDS; i < count;) {
      const uint32_t *op = code + i;
      const uint32_t words = op[0] >> SpvWordCountShift;
      const uint32_t opcode = op[0] & SpvOpCodeMask;
      if (opcode == SpvOpEntryPoint) {
         const char *name = (const char *)(op + 3);
         const char *end = memchr(name, 0, (words - 3) * sizeof(*op));
         if (!end)
            return false;
         const uint32_t first = 4 + (end - name) / sizeof(*op);
         for (uint32_t j = first; j < words; j++) {
            if (op[j] == inner) {
               if (*interface)
                  return false;
               *interface = i + j;
               (*removed_words)++;
            }
         }
      } else if (opcode == SpvOpVariable && words == 4 && op[2] == inner &&
                 op[3] == SpvStorageClassOutput) {
         declared = true;
         *removed_words += words;
      } else if ((opcode == SpvOpName || opcode == SpvOpDecorate) &&
                 words >= 2 && op[1] == inner) {
         *removed_words += words;
      } else {
         for (uint32_t j = 1; j < words; j++) {
            /* These operands encode a decoration or a literal index. */
            if ((opcode == SpvOpDecorate && j == 2) ||
                (opcode == SpvOpVectorShuffle && j >= 5) ||
                (opcode == SpvOpCompositeExtract && j >= 4) ||
                (opcode == SpvOpCompositeInsert && j >= 5))
               continue;
            if (op[j] == inner)
               return false;
         }
      }
      i += words;
   }
   return declared && *interface;
}

VkResult
vn_tess_isoline_lower(const VkShaderModuleCreateInfo *source,
                      enum vn_tess_isoline_domain domain,
                      VkShaderModuleCreateInfo *lowered)
{
   const uint32_t *code = source->pCode;
   const size_t count = source->codeSize / sizeof(*code);
   struct isoline_info info = { 0 };
   size_t interface = 0, removed_words = 0;
   if (!scan_module(source, SpvExecutionModelTessellationControl, &info) || !info.inner)
      return VK_NOT_READY;
   const bool declared = domain != VN_TESS_ISOLINE_UNSPECIFIED &&
                         info.domain == SpvExecutionModeIsolines;
   const bool inferred = domain != VN_TESS_ISOLINE_DECLARED &&
                         info.domain == SpvExecutionModeMax;
   if ((!declared && !inferred) ||
       !find_removals(code, count, info.inner, &interface, &removed_words))
      return VK_NOT_READY;

   const size_t output_size = (count - removed_words) * sizeof(*code);
   uint32_t *output = malloc(output_size);
   if (!output)
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   memcpy(output, code, SPIRV_HEADER_WORDS * sizeof(*code));
   size_t next = SPIRV_HEADER_WORDS;
   for (size_t i = SPIRV_HEADER_WORDS; i < count;) {
      const uint32_t *op = code + i;
      const uint32_t words = op[0] >> SpvWordCountShift;
      const uint32_t opcode = op[0] & SpvOpCodeMask;
      if (opcode == SpvOpEntryPoint) {
         output[next++] = ((words - 1) << SpvWordCountShift) | opcode;
         for (uint32_t j = 1; j < words; j++) {
            if (i + j != interface)
               output[next++] = op[j];
         }
      } else if (!((opcode == SpvOpVariable && words == 4 && op[2] == info.inner &&
                    op[3] == SpvStorageClassOutput) ||
                   ((opcode == SpvOpName || opcode == SpvOpDecorate) &&
                    words >= 2 && op[1] == info.inner))) {
         memcpy(output + next, op, words * sizeof(*op));
         next += words;
      }
      i += words;
   }
   *lowered = *source;
   lowered->pCode = output;
   lowered->codeSize = output_size;
   return VK_SUCCESS;
}

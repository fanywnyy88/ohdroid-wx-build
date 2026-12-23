/* SPDX-License-Identifier: MIT */
#include "vn_compute_statistics_runtime.h"

#include <stdlib.h>
#include <string.h>

#include "compiler/spirv/spirv.h"

struct fragment_builder {
   uint32_t *next_word;
   uint32_t next_id;
};

static uint32_t
fragment_id(struct fragment_builder *builder)
{
   return builder->next_id++;
}

static void
fragment_emit(struct fragment_builder *builder, SpvOp op, uint32_t count, const uint32_t *operands)
{
   *builder->next_word++ = ((count + 1) << SpvWordCountShift) | op;
   if (count) {
      memcpy(builder->next_word, operands, count * sizeof(uint32_t));
      builder->next_word += count;
   }
}

#define EMIT(builder, opcode, ...) do {                                         \
   const uint32_t operands[] = { __VA_ARGS__ };                                 \
   fragment_emit(builder, opcode, sizeof(operands) / sizeof(*operands), operands); \
} while (0)

VkResult
vn_fragment_statistics_instrument(const VkShaderModuleCreateInfo *source, const char *entry_name,
                                  uint32_t set, VkShaderModuleCreateInfo *instrumented)
{
   const uint32_t *code = source->pCode;
   const size_t count = source->codeSize / sizeof(uint32_t);
   const size_t header = 5;
   const size_t extra_words = 192;
   if (!code || source->codeSize % sizeof(uint32_t) || count < header ||
       code[0] != SpvMagicNumber || code[3] > UINT32_MAX - 32)
      return VK_NOT_READY;

   size_t type_start = 0, function_start = 0, entry_offset = 0, insertion = 0;
   uint32_t entry = 0, current = 0, void_type = 0, function_type = 0, uint_type = 0, bool_type = 0;
   uint32_t helper_input = 0;
   SpvScope scope = SpvScopeDevice;
   bool first_block = false;
   const bool full_interface = code[1] >= 0x10400;
   const SpvStorageClass storage = code[1] >= 0x10300 ? SpvStorageClassStorageBuffer : SpvStorageClassUniform;
   for (size_t i = header; i < count;) {
      const uint32_t *w = code + i;
      const uint32_t words = w[0] >> SpvWordCountShift;
      const SpvOp op = w[0] & SpvOpCodeMask;
      if (!words || words > count - i)
         return VK_NOT_READY;
      if (!type_start && op >= SpvOpTypeVoid && op <= SpvOpTypeForwardPointer)
         type_start = i;
      if (op == SpvOpMemoryModel && words == 3 && w[2] == SpvMemoryModelVulkan)
         scope = SpvScopeQueueFamily;
      if (op == SpvOpEntryPoint && words >= 4 && w[1] == SpvExecutionModelFragment) {
         const char *name = (const char *)(w + 3);
         if (!memchr(name, 0, (words - 3) * sizeof(uint32_t)))
            return VK_NOT_READY;
         if (!strcmp(name, entry_name)) {
            if (entry || (full_interface && words == UINT16_MAX))
               return VK_NOT_READY;
            entry = w[2];
            entry_offset = i;
         }
      }
      if (op == SpvOpDecorate && words == 4 && w[2] == SpvDecorationBuiltIn && w[3] == SpvBuiltInHelperInvocation)
         helper_input = w[1];
      if (op == SpvOpMemberDecorate && words == 5 && w[3] == SpvDecorationBuiltIn && w[4] == SpvBuiltInHelperInvocation)
         return VK_NOT_READY;
      if (op == SpvOpTypeBool && words == 2)
         bool_type = w[1];
      if (op == SpvOpTypeInt && words == 4 && w[2] == 32 && w[3] == 0)
         uint_type = w[1];
      if (op == SpvOpFunction && words == 5) {
         if (!function_start)
            function_start = i;
         current = w[2];
         if (current == entry) {
            void_type = w[1];
            function_type = w[4];
         }
      } else if (op == SpvOpLabel && current == entry && entry && !first_block) {
         first_block = true;
      } else if (first_block && current == entry && !insertion &&
                 op != SpvOpVariable && op != SpvOpLine && op != SpvOpNoLine) {
         insertion = i;
      }
      i += words;
   }
   if (!entry || !void_type || !type_start || !function_start || !insertion)
      return VK_NOT_READY;

   uint32_t uint_pointer = 0, input_pointer = 0;
   bool helper_is_input = false;
   for (size_t i = type_start; i < function_start; i += code[i] >> SpvWordCountShift) {
      const uint32_t *w = code + i;
      const uint32_t words = w[0] >> SpvWordCountShift;
      const SpvOp op = w[0] & SpvOpCodeMask;
      if (op == SpvOpTypePointer && words == 4) {
         if (w[2] == storage && w[3] == uint_type)
            uint_pointer = w[1];
         if (w[2] == SpvStorageClassInput && w[3] == bool_type)
            input_pointer = w[1];
      }
      if (op == SpvOpVariable && words >= 4 && w[2] == helper_input && w[3] == SpvStorageClassInput)
         helper_is_input = true;
   }
   if (helper_input && !helper_is_input)
      return VK_NOT_READY;

   const uint32_t entry_words = code[entry_offset] >> SpvWordCountShift;
   const size_t first_interface = 3 + (strlen(entry_name) + sizeof(uint32_t)) / sizeof(uint32_t);
   bool add_helper_interface = true;
   for (size_t i = first_interface; i < entry_words; ++i) {
      if (code[entry_offset + i] == helper_input)
         add_helper_interface = false;
   }
   if (entry_words > (uint32_t)UINT16_MAX - full_interface - add_helper_interface)
      return VK_NOT_READY;

   if (count > SIZE_MAX / sizeof(uint32_t) - extra_words)
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   uint32_t *output = malloc((count + extra_words) * sizeof(*output));
   if (!output)
      return VK_ERROR_OUT_OF_HOST_MEMORY;

   memcpy(output, code, header * sizeof(*output));
   struct fragment_builder builder = { output + header, code[3] };
   const bool add_uint = !uint_type, add_bool = !bool_type, add_pointer = !uint_pointer;
   if (add_uint)
      uint_type = fragment_id(&builder);
   if (add_bool)
      bool_type = fragment_id(&builder);
   if (add_pointer)
      uint_pointer = fragment_id(&builder);

   const bool add_helper_input = !helper_input;
   const bool add_input_pointer = add_helper_input && !input_pointer;
   if (add_input_pointer)
      input_pointer = fragment_id(&builder);
   if (add_helper_input)
      helper_input = fragment_id(&builder);

   const uint32_t block = fragment_id(&builder);
   const uint32_t pointer = fragment_id(&builder);
   const uint32_t counter = fragment_id(&builder);
   const uint32_t zero = fragment_id(&builder);
   const uint32_t one = fragment_id(&builder);
   const uint32_t maximum = fragment_id(&builder);
   const uint32_t atomic_scope = fragment_id(&builder);
   const uint32_t helper = fragment_id(&builder);
   const uint32_t carry = fragment_id(&builder);
   const uint32_t done = fragment_id(&builder);

   for (size_t i = header; i < count;) {
      const uint32_t words = code[i] >> SpvWordCountShift;
      if (i == entry_offset && (full_interface || add_helper_interface)) {
         *builder.next_word++ = ((words + full_interface + add_helper_interface) << SpvWordCountShift) | SpvOpEntryPoint;
         memcpy(builder.next_word, code + i + 1, (words - 1) * sizeof(*code));
         builder.next_word += words - 1;
         if (full_interface)
            *builder.next_word++ = counter;
         if (add_helper_interface)
            *builder.next_word++ = helper_input;
         i += words;
         continue;
      }
      if (i == type_start) {
         if (add_helper_input)
            EMIT(&builder, SpvOpDecorate, helper_input, SpvDecorationBuiltIn, SpvBuiltInHelperInvocation);
         EMIT(&builder, SpvOpDecorate, block,
              storage == SpvStorageClassStorageBuffer ? SpvDecorationBlock : SpvDecorationBufferBlock);
         EMIT(&builder, SpvOpMemberDecorate, block, 0, SpvDecorationOffset, 0);
         EMIT(&builder, SpvOpMemberDecorate, block, 1, SpvDecorationOffset, sizeof(uint32_t));
         EMIT(&builder, SpvOpDecorate, counter, SpvDecorationDescriptorSet, set);
         EMIT(&builder, SpvOpDecorate, counter, SpvDecorationBinding, 0);
      }
      if (i == function_start) {
         if (add_uint)
            EMIT(&builder, SpvOpTypeInt, uint_type, 32, 0);
         if (add_bool)
            EMIT(&builder, SpvOpTypeBool, bool_type);
         if (add_input_pointer)
            EMIT(&builder, SpvOpTypePointer, input_pointer, SpvStorageClassInput, bool_type);
         if (add_helper_input)
            EMIT(&builder, SpvOpVariable, input_pointer, helper_input, SpvStorageClassInput);
         if (add_pointer)
            EMIT(&builder, SpvOpTypePointer, uint_pointer, storage, uint_type);
         EMIT(&builder, SpvOpTypeStruct, block, uint_type, uint_type);
         EMIT(&builder, SpvOpTypePointer, pointer, storage, block);
         EMIT(&builder, SpvOpConstant, uint_type, zero, 0);
         EMIT(&builder, SpvOpConstant, uint_type, one, 1);
         EMIT(&builder, SpvOpConstant, uint_type, maximum, UINT32_MAX);
         EMIT(&builder, SpvOpConstant, uint_type, atomic_scope, scope);
         EMIT(&builder, SpvOpVariable, pointer, counter, storage);

         /* Atomic return values in helper invocations are poison. */
         const uint32_t label = fragment_id(&builder);
         const uint32_t is_helper = fragment_id(&builder);
         const uint32_t count_start = fragment_id(&builder);
         const uint32_t carry_done = fragment_id(&builder);
         const uint32_t low = fragment_id(&builder);
         const uint32_t high = fragment_id(&builder);
         const uint32_t previous = fragment_id(&builder);
         const uint32_t overflow = fragment_id(&builder);
         EMIT(&builder, SpvOpFunction, void_type, helper, SpvFunctionControlMaskNone, function_type);
         EMIT(&builder, SpvOpLabel, label);
         EMIT(&builder, SpvOpLoad, bool_type, is_helper, helper_input);
         EMIT(&builder, SpvOpSelectionMerge, done, SpvSelectionControlMaskNone);
         EMIT(&builder, SpvOpBranchConditional, is_helper, done, count_start);
         EMIT(&builder, SpvOpLabel, count_start);
         EMIT(&builder, SpvOpAccessChain, uint_pointer, low, counter, zero);
         EMIT(&builder, SpvOpAtomicIAdd, uint_type, previous, low, atomic_scope, zero, one);
         EMIT(&builder, SpvOpIEqual, bool_type, overflow, previous, maximum);
         EMIT(&builder, SpvOpSelectionMerge, carry_done, SpvSelectionControlMaskNone);
         EMIT(&builder, SpvOpBranchConditional, overflow, carry, carry_done);
         EMIT(&builder, SpvOpLabel, carry);
         EMIT(&builder, SpvOpAccessChain, uint_pointer, high, counter, one);
         EMIT(&builder, SpvOpAtomicIAdd, uint_type, fragment_id(&builder), high, atomic_scope, zero, one);
         EMIT(&builder, SpvOpBranch, carry_done);
         EMIT(&builder, SpvOpLabel, carry_done);
         EMIT(&builder, SpvOpBranch, done);
         EMIT(&builder, SpvOpLabel, done);
         fragment_emit(&builder, SpvOpReturn, 0, NULL);
         fragment_emit(&builder, SpvOpFunctionEnd, 0, NULL);
      }
      if (i == insertion)
         EMIT(&builder, SpvOpFunctionCall, void_type, fragment_id(&builder), helper);
      memcpy(builder.next_word, code + i, words * sizeof(*code));
      builder.next_word += words;
      i += words;
   }

   output[3] = builder.next_id;
   *instrumented = (VkShaderModuleCreateInfo) { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
      .pCode = output, .codeSize = (builder.next_word - output) * sizeof(*output) };
   return VK_SUCCESS;
}

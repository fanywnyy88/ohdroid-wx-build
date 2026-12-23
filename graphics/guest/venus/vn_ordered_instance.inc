/* SPDX-License-Identifier: MIT */

/* Read a logical draw builtin from a private uniform while leaving the
 * vertex inputs and all the other builtins on the native path.
 */
static VkResult
vn_ordered_uniform_builtin(const VkShaderModuleCreateInfo *source, const char *entry,
                           SpvBuiltIn builtin, uint32_t set, uint32_t offset,
                           VkShaderModuleCreateInfo *variant)
{
   const size_t header = 5;
   const uint32_t *code = source->pCode;
   const size_t count = source->codeSize / sizeof(*code);
   if (!code || source->codeSize % sizeof(*code) || count < header ||
       code[0] != SpvMagicNumber)
      return VK_ERROR_FEATURE_NOT_PRESENT;

   size_t types = 0, functions = 0, entry_offset = 0;
   uint32_t input = 0;
   bool complex_entry = false, has_input = false;
   for (size_t i = header; i < count;) {
      const uint32_t *word = code + i;
      const unsigned words = word[0] >> SpvWordCountShift;
      const SpvOp op = word[0] & SpvOpCodeMask;
      if (!words || words > count - i)
         return VK_ERROR_FEATURE_NOT_PRESENT;
      if (!types && op >= SpvOpTypeVoid && op <= SpvOpTypeForwardPointer)
         types = i;
      if (!functions && op == SpvOpFunction)
         functions = i;
      if (op == SpvOpEntryPoint) {
         if (entry_offset || words < 4 || word[1] != SpvExecutionModelVertex ||
             !memchr(word + 3, 0, (words - 3) * sizeof(*word)) ||
             strcmp((const char *)(word + 3), entry))
            complex_entry = true;
         entry_offset = i;
      }
      if (op == SpvOpDecorate && words == 4 &&
          word[2] == SpvDecorationBuiltIn && word[3] == builtin) {
         if (input)
            return VK_ERROR_FEATURE_NOT_PRESENT;
         input = word[1];
      }
      if (op == SpvOpMemberDecorate && words == 5 &&
          word[3] == SpvDecorationBuiltIn && word[4] == builtin)
         return VK_ERROR_FEATURE_NOT_PRESENT;
      if (op == SpvOpVariable && words >= 4 && input && word[2] == input &&
          word[3] == SpvStorageClassInput)
         has_input = true;
      i += words;
   }
   if (!input)
      return VK_NOT_READY;
   if (!has_input || !entry_offset || complex_entry || !types || !functions)
      return VK_ERROR_FEATURE_NOT_PRESENT;

   uint32_t scalar = 0;
   size_t loads = 0;
   for (size_t i = functions; i < count;) {
      const uint32_t *word = code + i;
      const unsigned words = word[0] >> SpvWordCountShift;
      const SpvOp op = word[0] & SpvOpCodeMask;
      if (op == SpvOpLoad && words == 4 && word[3] == input) {
         if (scalar && scalar != word[1])
            return VK_ERROR_FEATURE_NOT_PRESENT;
         scalar = word[1];
         loads++;
      } else {
         /* No aliases of the input pointer are part of this lowering. */
         for (unsigned j = 1; j < words; j++) {
            if (word[j] == input)
               return VK_ERROR_FEATURE_NOT_PRESENT;
         }
      }
      i += words;
   }
   if (!loads)
      return VK_NOT_READY;

   const bool append_interface = code[1] >= 0x10400;
   if (append_interface && (code[entry_offset] >> SpvWordCountShift) == UINT16_MAX)
      return VK_ERROR_FEATURE_NOT_PRESENT;

   enum { NEW_GLOBAL_WORDS = 36, ACCESS_WORDS = 5, NEW_GLOBAL_IDS = 5 };
   if (count > SIZE_MAX / sizeof(*code) - NEW_GLOBAL_WORDS ||
       loads > (SIZE_MAX / sizeof(*code) - count - NEW_GLOBAL_WORDS) / ACCESS_WORDS ||
       code[3] > UINT32_MAX - NEW_GLOBAL_IDS ||
       loads > UINT32_MAX - NEW_GLOBAL_IDS - code[3])
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   const size_t size = count + NEW_GLOBAL_WORDS + loads * ACCESS_WORDS;
   uint32_t *output = malloc(size * sizeof(*output));
   if (!output)
      return VK_ERROR_OUT_OF_HOST_MEMORY;

   uint32_t next_id = code[3];
   const uint32_t block = next_id++, block_ptr = next_id++, value_ptr = next_id++;
   const uint32_t zero = next_id++, uniform = next_id++;
   memcpy(output, code, header * sizeof(*code));
   uint32_t *dst = output + header;
   for (size_t i = header; i < count;) {
      const uint32_t *word = code + i;
      const unsigned words = word[0] >> SpvWordCountShift;
      const SpvOp op = word[0] & SpvOpCodeMask;

      if (i == types) {
         const uint32_t annotations[] = {
            (3u << SpvWordCountShift) | SpvOpDecorate, block, SpvDecorationBlock,
            (5u << SpvWordCountShift) | SpvOpMemberDecorate, block, 0, SpvDecorationOffset,
               offset,
            (4u << SpvWordCountShift) | SpvOpDecorate, uniform, SpvDecorationDescriptorSet, set,
            (4u << SpvWordCountShift) | SpvOpDecorate, uniform, SpvDecorationBinding, 0,
         };
         memcpy(dst, annotations, sizeof(annotations));
         dst += ARRAY_SIZE(annotations);
      }
      if (i == functions) {
         const uint32_t globals[] = {
            (3u << SpvWordCountShift) | SpvOpTypeStruct, block, scalar,
            (4u << SpvWordCountShift) | SpvOpTypePointer, block_ptr, SpvStorageClassUniform, block,
            (4u << SpvWordCountShift) | SpvOpTypePointer, value_ptr, SpvStorageClassUniform, scalar,
            (4u << SpvWordCountShift) | SpvOpConstant, scalar, zero, 0,
            (4u << SpvWordCountShift) | SpvOpVariable, block_ptr, uniform, SpvStorageClassUniform,
         };
         memcpy(dst, globals, sizeof(globals));
         dst += ARRAY_SIZE(globals);
      }
      if (i == entry_offset && append_interface) {
         *dst++ = word[0] + (1u << SpvWordCountShift);
         memcpy(dst, word + 1, (words - 1) * sizeof(*word));
         dst += words - 1;
         *dst++ = uniform;
      } else if (op == SpvOpLoad && words == 4 && word[3] == input) {
         const uint32_t result = next_id++;
         *dst++ = (5u << SpvWordCountShift) | SpvOpAccessChain;
         *dst++ = value_ptr;
         *dst++ = result;
         *dst++ = uniform;
         *dst++ = zero;
         *dst++ = word[0];
         *dst++ = word[1];
         *dst++ = word[2];
         *dst++ = result;
      } else {
         memcpy(dst, word, words * sizeof(*word));
         dst += words;
      }
      i += words;
   }

   output[3] = next_id;
   *variant = *source;
   variant->pCode = output;
   variant->codeSize = (dst - output) * sizeof(*output);
   return VK_SUCCESS;
}

static VkResult
vn_ordered_instance_variant(const VkShaderModuleCreateInfo *source,
                            const char *entry, uint32_t set,
                            VkShaderModuleCreateInfo *variant)
{
   return vn_ordered_uniform_builtin(source, entry, SpvBuiltInBaseInstance, set,
                                     offsetof(VkDrawIndexedIndirectCommand, firstInstance), variant);
}

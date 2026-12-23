/* SPDX-License-Identifier: MIT */
#include "vn_geometry_clip.h"

#include <assert.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include "compiler/spirv/spirv.h"

enum { HEADER_WORDS = 5, MAX_CLIP_DISTANCES = 8 };

struct clip_module {
   const uint32_t *code;
   size_t words;
   const uint32_t *entry;
   const uint32_t *first_type;
   const uint32_t *first_function;
   uint32_t float_type;
   uint32_t uint_type;
   size_t entry_returns;
   bool clip_capability;
   bool cull_capability;
   bool clip_builtin;
   bool cull_builtin;
};

static uint32_t
instruction_words(const uint32_t *op)
{
   return *op >> SpvWordCountShift;
}

static SpvOp
instruction_opcode(const uint32_t *op)
{
   return *op & SpvOpCodeMask;
}

static void
record_clip_builtin(struct clip_module *mod, uint32_t builtin)
{
   mod->clip_builtin |= builtin == SpvBuiltInClipDistance;
   mod->cull_builtin |= builtin == SpvBuiltInCullDistance;
}

static bool
scan_module(const VkShaderModuleCreateInfo *source, struct clip_module *mod)
{
   mod->code = source->pCode;
   mod->words = source->codeSize / sizeof(*mod->code);
   if (!mod->code || source->codeSize % sizeof(*mod->code) ||
       mod->words < HEADER_WORDS || mod->code[0] != SpvMagicNumber)
      return false;

   bool in_entry = false;
   for (size_t i = HEADER_WORDS; i < mod->words;) {
      const uint32_t *op = mod->code + i;
      const uint32_t words = instruction_words(op);
      const SpvOp opcode = instruction_opcode(op);
      if (!words || words > mod->words - i)
         return false;
      if (!mod->first_type && opcode >= SpvOpTypeVoid && opcode <= SpvOpTypeForwardPointer)
         mod->first_type = op;
      switch (opcode) {
      case SpvOpCapability:
         if (words == 2) {
            mod->clip_capability |= op[1] == SpvCapabilityClipDistance;
            mod->cull_capability |= op[1] == SpvCapabilityCullDistance;
         }
         break;
      case SpvOpEntryPoint:
         if (words < 4 || mod->entry)
            return false;
         mod->entry = op;
         break;
      case SpvOpDecorate:
         if (words == 4 && op[2] == SpvDecorationBuiltIn)
            record_clip_builtin(mod, op[3]);
         break;
      case SpvOpMemberDecorate:
         if (words == 5 && op[3] == SpvDecorationBuiltIn)
            record_clip_builtin(mod, op[4]);
         break;
      case SpvOpTypeFloat:
         if (words == 3 && op[2] == 32)
            mod->float_type = op[1];
         break;
      case SpvOpTypeInt:
         if (words == 4 && op[2] == 32 && !op[3])
            mod->uint_type = op[1];
         break;
      case SpvOpFunction:
         if (!mod->first_function)
            mod->first_function = op;
         in_entry = mod->entry && words == 5 && op[2] == mod->entry[2];
         break;
      case SpvOpFunctionEnd:
         in_entry = false;
         break;
      case SpvOpReturn:
         mod->entry_returns += in_entry;
         break;
      default:
         break;
      }
      i += words;
   }
   return mod->entry && mod->first_type && mod->first_function;
}

/* Find one declaration by result ID. The ID is usually the first operand
 * for types and the second operand for variables or constants.
 */
static const uint32_t *
find_declaration(const struct clip_module *mod, SpvOp opcode, uint32_t id_operand,
                 uint32_t id, uint32_t min_words)
{
   for (const uint32_t *op = mod->first_type; op < mod->first_function;
        op += instruction_words(op)) {
      if (instruction_opcode(op) == opcode && instruction_words(op) >= min_words &&
          op[id_operand] == id)
         return op;
   }
   return NULL;
}

static uint32_t
clip_array_length(const struct clip_module *mod, uint32_t type)
{
   const uint32_t *array = find_declaration(mod, SpvOpTypeArray, 1, type, 4);
   if (!array || array[2] != mod->float_type)
      return 0;
   const uint32_t *length = find_declaration(mod, SpvOpConstant, 2, array[3], 4);
   if (!length || instruction_words(length) != 4 || length[3] > MAX_CLIP_DISTANCES)
      return 0;
   return length[3];
}

uint32_t
vn_geometry_clip_count(const VkShaderModuleCreateInfo *source)
{
   struct clip_module mod = {0};
   if (!scan_module(source, &mod) || !mod.clip_capability ||
       mod.entry[1] != SpvExecutionModelGeometry)
      return 0;

   const uint32_t entry_words = instruction_words(mod.entry);
   const char *name = (const char *)(mod.entry + 3);
   const char *end = memchr(name, 0, (entry_words - 3) * sizeof(*mod.entry));
   if (!end)
      return 0;
   const uint32_t first_interface = 4 + (end - name) / sizeof(*mod.entry);
   uint32_t count = 0;

   for (const uint32_t *op = mod.code + HEADER_WORDS; op < mod.first_type;
        op += instruction_words(op)) {
      const uint32_t words = instruction_words(op);
      const bool direct = instruction_opcode(op) == SpvOpDecorate && words == 4 &&
         op[2] == SpvDecorationBuiltIn && op[3] == SpvBuiltInClipDistance;
      const bool member = instruction_opcode(op) == SpvOpMemberDecorate && words == 5 &&
         op[3] == SpvDecorationBuiltIn && op[4] == SpvBuiltInClipDistance;
      if (!direct && !member)
         continue;
      for (uint32_t i = first_interface; i < entry_words; i++) {
         if (direct && mod.entry[i] != op[1])
            continue;
         const uint32_t *var = find_declaration(&mod, SpvOpVariable, 2, mod.entry[i], 4);
         if (!var || var[3] != SpvStorageClassOutput)
            continue;
         const uint32_t *ptr = find_declaration(&mod, SpvOpTypePointer, 1, var[1], 4);
         if (!ptr)
            continue;
         uint32_t type = ptr[3];
         if (member) {
            if (type != op[1])
               continue;
            const uint32_t *block = find_declaration(&mod, SpvOpTypeStruct, 1, type, 2);
            if (!block || op[2] >= instruction_words(block) - 2)
               continue;
            type = block[2 + op[2]];
         }
         const uint32_t length = clip_array_length(&mod, type);
         /* A lowered standalone output may coexist with a dormant
          * one-element gl_PerVertex member in the original shader.
          */
         if (length > count)
            count = length;
      }
   }
   return count;
}

static uint32_t
instruction(SpvOp opcode, uint32_t words)
{
   return (words << SpvWordCountShift) | opcode;
}

VkResult
vn_geometry_clip_seed(const VkShaderModuleCreateInfo *source, uint32_t count,
                      VkShaderModuleCreateInfo *seeded)
{
   struct clip_module mod = {0};
   if (!count || count > MAX_CLIP_DISTANCES || !scan_module(source, &mod) ||
       (mod.clip_capability && mod.clip_builtin) || (mod.cull_capability && mod.cull_builtin) ||
       !mod.entry_returns ||
       (mod.entry[1] != SpvExecutionModelVertex &&
        mod.entry[1] != SpvExecutionModelTessellationEvaluation) ||
       instruction_words(mod.entry) == UINT16_MAX || mod.code[3] > UINT32_MAX - 8)
      return VK_NOT_READY;

   uint32_t bound = mod.code[3];
   const uint32_t uint_type = mod.uint_type ? mod.uint_type : bound++;
   const uint32_t float_type = mod.float_type ? mod.float_type : bound++;
   const uint32_t length = bound++;
   const uint32_t one = bound++;
   const uint32_t array = bound++;
   const uint32_t positive = bound++;
   const uint32_t ptr = bound++;
   const uint32_t variable = bound++;

   const uint32_t capability[] = { instruction(SpvOpCapability, 2), SpvCapabilityClipDistance };
   const uint32_t decorate[] = { instruction(SpvOpDecorate, 4), variable,
                                 SpvDecorationBuiltIn, SpvBuiltInClipDistance };
   const uint32_t declarations[] = {
      instruction(SpvOpConstant, 4), uint_type, length, count,
      instruction(SpvOpConstant, 4), float_type, one, 0x3f800000,
      instruction(SpvOpTypeArray, 4), array, float_type, length,
   };
   const uint32_t output_var[] = {
      instruction(SpvOpTypePointer, 4), ptr, SpvStorageClassOutput, array,
      instruction(SpvOpVariable, 4), ptr, variable, SpvStorageClassOutput,
   };
   const uint32_t store[] = { instruction(SpvOpStore, 3), variable, positive };
   const size_t added_bytes = (mod.clip_capability ? 0 : sizeof(capability)) +
      sizeof(decorate) + sizeof(declarations) +
      sizeof(output_var) + sizeof(uint32_t) * (4 + count + 4 * !mod.uint_type + 3 * !mod.float_type);
   if (added_bytes > SIZE_MAX - source->codeSize ||
       mod.entry_returns > (SIZE_MAX - source->codeSize - added_bytes) / sizeof(store))
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   const size_t size = source->codeSize + added_bytes + mod.entry_returns * sizeof(store);

   uint32_t *code = malloc(size);
   if (!code)
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   memcpy(code, mod.code, HEADER_WORDS * sizeof(*code));
   code[3] = bound;
   uint32_t *next = code + HEADER_WORDS;
   if (!mod.clip_capability) {
      memcpy(next, capability, sizeof(capability));
      next += sizeof(capability) / sizeof(*next);
   }

   bool in_entry = false;
   for (const uint32_t *op = mod.code + HEADER_WORDS; op < mod.code + mod.words;
        op += instruction_words(op)) {
      const uint32_t words = instruction_words(op);
      const SpvOp opcode = instruction_opcode(op);
      if (op == mod.first_type) {
         memcpy(next, decorate, sizeof(decorate));
         next += sizeof(decorate) / sizeof(*next);
      }
      if (op == mod.first_function) {
         if (!mod.uint_type) {
            *next++ = instruction(SpvOpTypeInt, 4);
            *next++ = uint_type;
            *next++ = 32;
            *next++ = 0;
         }
         if (!mod.float_type) {
            *next++ = instruction(SpvOpTypeFloat, 3);
            *next++ = float_type;
            *next++ = 32;
         }
         memcpy(next, declarations, sizeof(declarations));
         next += sizeof(declarations) / sizeof(*next);
         *next++ = instruction(SpvOpConstantComposite, 3 + count);
         *next++ = array;
         *next++ = positive;
         for (uint32_t i = 0; i < count; i++)
            *next++ = one;
         memcpy(next, output_var, sizeof(output_var));
         next += sizeof(output_var) / sizeof(*next);
      }
      if (opcode == SpvOpFunction)
         in_entry = words == 5 && op[2] == mod.entry[2];
      else if (opcode == SpvOpFunctionEnd)
         in_entry = false;
      if (in_entry && opcode == SpvOpReturn) {
         memcpy(next, store, sizeof(store));
         next += sizeof(store) / sizeof(*next);
      }
      memcpy(next, op, words * sizeof(*next));
      if (op == mod.entry) {
         *next = instruction(SpvOpEntryPoint, words + 1);
         next[words] = variable;
         next++;
      }
      next += words;
   }
   assert((size_t)(next - code) * sizeof(*next) == size);
   *seeded = *source;
   seeded->codeSize = size;
   seeded->pCode = code;
   return VK_SUCCESS;
}

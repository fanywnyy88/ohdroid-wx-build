/* SPDX-License-Identifier: MIT */
#include "vn_int64.h"
#include "vn_geometry_clip.h"
#include "vn_viewport.h"
#include "vn_tess_isoline.h"

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#define SPV_ENABLE_UTILITY_CODE
#define SpvHasResultAndType vn_int64_spv_has_result
#include "compiler/spirv/spirv.h"
extern inline void vn_int64_spv_has_result(SpvOp, bool *, bool *);

struct words64 {
   uint32_t lo, hi;
};

struct int64_spec_division {
   uint32_t a, b;
   bool signed_operands;
   struct words64 quotient, remainder;
};

struct int64_varying {
   uint32_t id, type, element_type, location, component;
   uint32_t first_raw, raw_count;
   SpvStorageClass storage;
   unsigned lanes, elements, array_depth;
   bool located, flat, invariant, noperspective, centroid, sample;
   struct int64_varying *members;
   unsigned member_count;
   bool block;
};

struct int64_varying_entry {
   const uint32_t *code;
   const uint32_t *interfaces;
};

enum int64_input_phase {
   INT64_INPUT_DONE,
   INT64_INPUT_BEFORE_LABEL,
   INT64_INPUT_AFTER_LABEL,
};

struct int64_shader {
   const uint32_t **defs;
   uint8_t *memory_types;
   struct int64_spec_decoration *specializations;
   struct vn_int64_spec_map *spec_map;
   size_t specialization_count;
   struct int64_varying *varyings;
   struct int64_varying_entry *varying_entries;
   size_t varying_count, varying_entry_count;
   uint32_t varying_input_pointer, varying_output_pointer;
   uint32_t *private_varying_pointers;
   const struct int64_varying_entry *current_varying_entry;
   enum int64_input_phase varying_input_phase;
   uint32_t bound;
   uint32_t next_id;
   uint32_t version;
   uint32_t u32, boolean, pair, product;
   uint32_t zero, one, shift_mask, word_bits, sign_bit;
   uint32_t true_value;
   uint32_t div_function, div_function_type, div_result_type;
   uint32_t zero_pair, double_word_bits;
   uint32_t vector_indices[5];
   bool scalar_block_layout;
   bool specialization_expression;
   struct int64_spec_division spec_division;
   uint32_t *code;
   size_t size, capacity;
   VkResult status;
};

struct int64_spec_id {
   uint32_t original;
   uint32_t high;
   bool split;
};

struct vn_int64_spec_map {
   size_t count;
   struct int64_spec_id ids[];
};

struct int64_spec_decoration {
   uint32_t target;
   uint32_t id;
   struct words64 words;
   uint32_t high_id;
   bool split;
};

enum int64_layout {
   INT64_SCALAR_LAYOUT = 1,
   INT64_VECTOR_LAYOUT = 2,
};

static unsigned
opcode(const uint32_t *w)
{
   return w[0] & 0xffff;
}

static unsigned
word_count(const uint32_t *w)
{
   return w[0] >> 16;
}

static const uint32_t *
def(const struct int64_shader *s, uint32_t id)
{
   return id < s->bound ? s->defs[id] : NULL;
}

static uint32_t
type_of(const struct int64_shader *s, uint32_t id)
{
   const uint32_t *w = def(s, id);
   if (!w)
      return 0;
   bool result, type;
   SpvHasResultAndType(opcode(w), &result, &type);
   return type ? w[1] : 0;
}

static bool
int_type(const struct int64_shader *s, uint32_t id, unsigned width)
{
   const uint32_t *w = def(s, id);
   return w && opcode(w) == SpvOpTypeInt && word_count(w) == 4 && w[2] == width;
}

static bool
is_wide(const struct int64_shader *s, uint32_t id)
{
   return int_type(s, type_of(s, id), 64);
}

static const uint32_t *
vector_type(const struct int64_shader *s, uint32_t id)
{
   const uint32_t *w = def(s, id);
   return w && opcode(w) == SpvOpTypeVector && word_count(w) == 4 ? w : NULL;
}

static unsigned
wide_vector_size(const struct int64_shader *s, uint32_t id)
{
   const uint32_t *w = vector_type(s, id);
   return w && int_type(s, w[2], 64) ? w[3] : 0;
}

static uint8_t
remapped_layout(const struct int64_shader *s, uint32_t id)
{
   if (id >= s->bound)
      return 0;
   if (int_type(s, id, 64))
      return INT64_SCALAR_LAYOUT;
   return s->memory_types[id];
}

static bool
affected_type(const struct int64_shader *s, uint32_t id)
{
   return remapped_layout(s, id) != 0;
}

static bool
affected_value(const struct int64_shader *s, uint32_t id)
{
   return affected_type(s, type_of(s, id));
}

static bool
pair_type(const struct int64_shader *s, uint32_t id)
{
   const uint32_t *w = vector_type(s, id);
   return w && w[3] == 2 && int_type(s, w[2], 32);
}

static bool
physical_pointer(const struct int64_shader *s, uint32_t id)
{
   const uint32_t *w = def(s, id);
   return w && opcode(w) == SpvOpTypePointer && word_count(w) == 4 &&
          w[2] == SpvStorageClassPhysicalStorageBuffer;
}

static bool
pointer_vector_bitcast(const struct int64_shader *s)
{
   return s->version >= 0x00010500; /* SPIR-V 1.5 */
}

static void
append(struct int64_shader *s, const uint32_t *w, size_t count)
{
   if (s->status != VK_SUCCESS)
      return;

   if (count > SIZE_MAX / sizeof(*w) - s->size) {
      s->status = VK_ERROR_OUT_OF_HOST_MEMORY;
      return;
   }
   if (count > s->capacity - s->size) {
      size_t needed = s->size + count;
      size_t capacity = s->capacity <= SIZE_MAX / sizeof(*w) / 2 ? 2 * s->capacity : needed;
      if (capacity < needed)
         capacity = needed;
      uint32_t *code = realloc(s->code, capacity * sizeof(*w));
      if (!code) {
         s->status = VK_ERROR_OUT_OF_HOST_MEMORY;
         return;
      }
      s->code = code;
      s->capacity = capacity;
   }
   memcpy(s->code + s->size, w, count * sizeof(*w));
   s->size += count;
}

static void
emit_spec_op(struct int64_shader *s, SpvOp op, uint32_t type, uint32_t result,
             const uint32_t *operands, unsigned count)
{
   const uint32_t header[] = { SpvOpSpecConstantOp | ((4u + count) << 16), type, result, op };
   append(s, header, 4);
   append(s, operands, count);
}

static void
emit_instruction(struct int64_shader *s, const uint32_t *w, unsigned count)
{
   if (!s->specialization_expression) {
      append(s, w, count);
      return;
   }

   const SpvOp op = opcode(w);
   switch (op) {
   case SpvOpConstant:
   case SpvOpUndef:
      append(s, w, count);
      break;
   case SpvOpCompositeConstruct: {
      const uint32_t header = SpvOpSpecConstantComposite | (count << 16);
      append(s, &header, 1);
      append(s, w + 1, count - 1);
      break;
   }
   case SpvOpCopyObject:
      if (w[1] == s->pair) {
         const uint32_t args[] = { w[3], w[3], 0, 1 };
         emit_spec_op(s, SpvOpVectorShuffle, w[1], w[2], args, 4);
      } else {
         const uint32_t args[] = { s->true_value, w[3], w[3] };
         emit_spec_op(s, SpvOpSelect, w[1], w[2], args, 3);
      }
      break;
   case SpvOpIAdd:
   case SpvOpISub:
   case SpvOpIMul:
   case SpvOpNot:
   case SpvOpShiftRightLogical:
   case SpvOpShiftRightArithmetic:
   case SpvOpShiftLeftLogical:
   case SpvOpBitwiseOr:
   case SpvOpBitwiseXor:
   case SpvOpBitwiseAnd:
   case SpvOpCompositeExtract:
   case SpvOpCompositeInsert:
   case SpvOpLogicalOr:
   case SpvOpLogicalAnd:
   case SpvOpLogicalNot:
   case SpvOpLogicalNotEqual:
   case SpvOpSelect:
   case SpvOpIEqual:
   case SpvOpINotEqual:
   case SpvOpULessThan:
   case SpvOpUGreaterThanEqual:
      emit_spec_op(s, op, w[1], w[2], w + 3, count - 3);
      break;
   default:
      s->status = VK_ERROR_FEATURE_NOT_PRESENT;
      break;
   }
}

#define EMIT(s, op, ...)                                                \
   do {                                                                 \
      uint32_t words[] = { SpvOp##op, __VA_ARGS__ };                      \
      const unsigned count = sizeof(words) / sizeof(words[0]);          \
      words[0] |= count << 16;                                          \
      emit_instruction(s, words, count);                                 \
   } while (0)

static uint32_t
new_id(struct int64_shader *s)
{
   /* SPIR-V bounds are limited to 0x3fffff. */
   if (s->status != VK_SUCCESS)
      return 0;
   if (s->next_id == 0x3fffff) {
      s->status = VK_ERROR_FEATURE_NOT_PRESENT;
      return 0;
   }
   return s->next_id++;
}

static bool
varying_storage(SpvStorageClass storage)
{
   return storage == SpvStorageClassInput || storage == SpvStorageClassOutput;
}

static uint32_t
varying_array_length(const struct int64_shader *s, const uint32_t *array)
{
   const uint32_t *length = def(s, array[3]);
   if (!length || opcode(length) != SpvOpConstant || word_count(length) != 4 ||
       !int_type(s, length[1], 32))
      return 0;
   return length[3];
}

static bool
varying_shape(const struct int64_shader *s, uint32_t type, struct int64_varying *varying)
{
   unsigned elements = 1, depth = 0;
   uint32_t element_type = type;
   const uint32_t *element = def(s, element_type);
   while (element && opcode(element) == SpvOpTypeArray) {
      if (word_count(element) != 4 || ++depth >= s->bound)
         return false;
      const uint32_t length = varying_array_length(s, element);
      if (!length || length > UINT16_MAX / elements)
         return false;
      elements *= length;
      element_type = element[2];
      element = def(s, element_type);
   }
   const unsigned lanes = int_type(s, element_type, 64) ? 1 : wide_vector_size(s, element_type);
   if (!lanes || lanes > 4 || elements > (UINT16_MAX - 3) / lanes)
      return false;
   if (varying) {
      varying->type = type;
      varying->element_type = element_type;
      varying->lanes = lanes;
      varying->elements = elements;
      varying->array_depth = depth;
   }
   return true;
}

static bool
describe_varying(const struct int64_shader *s, const uint32_t *w, struct int64_varying *varying)
{
   if (opcode(w) != SpvOpVariable || word_count(w) < 4 || !varying_storage(w[3]))
      return false;
   const uint32_t *ptr = def(s, w[1]);
   if (!ptr || opcode(ptr) != SpvOpTypePointer || word_count(ptr) != 4)
      return false;
   const uint32_t type = ptr[3];
   unsigned members = 0;
   if (!varying_shape(s, type, varying)) {
      const uint32_t *structure = def(s, type);
      if (!structure || opcode(structure) != SpvOpTypeStruct)
         return false;
      for (unsigned i = 2; i < word_count(structure); i++) {
         if (varying_shape(s, structure[i], NULL)) {
            members = word_count(structure) - 2;
            break;
         }
      }
      if (!members)
         return false;
   }
   if (varying) {
      varying->id = w[2];
      varying->type = type;
      varying->storage = w[3];
      varying->member_count = members;
   }
   return true;
}

static bool
varying_block_type(const struct int64_shader *s, uint32_t type)
{
   if (!s->private_varying_pointers)
      return false;
   for (size_t i = 0; i < s->varying_count; i++) {
      if (s->varyings[i].member_count && s->varyings[i].type == type)
         return true;
   }
   return false;
}

static bool
varying_access_opcode(SpvOp op)
{
   return op == SpvOpAccessChain || op == SpvOpInBoundsAccessChain ||
          op == SpvOpPtrAccessChain || op == SpvOpInBoundsPtrAccessChain ||
          op == SpvOpCopyObject;
}

static unsigned
native_varying_span(const struct int64_shader *s, uint32_t type, unsigned component)
{
   unsigned elements = 1;
   const uint32_t *w = def(s, type);
   for (uint32_t depth = 0; w && (opcode(w) == SpvOpTypeArray || opcode(w) == SpvOpTypeMatrix); depth++) {
      if (word_count(w) != 4 || depth >= s->bound)
         return 0;
      const unsigned length = opcode(w) == SpvOpTypeArray ? varying_array_length(s, w) : w[3];
      if (!length || length > UINT16_MAX / elements)
         return 0;
      elements *= length;
      type = w[2];
      w = def(s, type);
   }
   unsigned lanes = 1;
   if (w && opcode(w) == SpvOpTypeVector && word_count(w) == 4) {
      lanes = w[3];
      w = def(s, w[2]);
   }
   if (!w || (opcode(w) != SpvOpTypeFloat && opcode(w) != SpvOpTypeInt) ||
       word_count(w) < 3 || lanes < 1 || lanes > 4 || !w[2] || w[2] > 64 ||
       (opcode(w) == SpvOpTypeInt && w[2] == 64))
      return 0;
   return elements * ((component + lanes * (w[2] > 32 ? 2 : 1) + 3) / 4);
}

static int
compare_varying_ids(const void *left, const void *right)
{
   const struct int64_varying *a = left, *b = right;
   return a->id > b->id ? 1 : a->id < b->id ? -1 : 0;
}

static struct int64_varying *
find_varying(const struct int64_shader *s, uint32_t id)
{
   if (!s->varying_count)
      return NULL;
   const struct int64_varying key = { .id = id };
   return bsearch(&key, s->varyings, s->varying_count, sizeof(*s->varyings), compare_varying_ids);
}

static bool
varying_block_address(const struct int64_shader *s, uint32_t id)
{
   for (uint32_t depth = 0; depth < s->bound; depth++) {
      const struct int64_varying *varying = find_varying(s, id);
      if (varying)
         return varying->member_count != 0;
      const uint32_t *w = def(s, id);
      if (!w || !varying_access_opcode(opcode(w)) || word_count(w) < 4)
         return false;
      id = w[3];
   }
   return false;
}

static const uint32_t *
entry_interfaces(const uint32_t *w)
{
   if (word_count(w) < 4)
      return NULL;
   const char *name = (const char *)(w + 3);
   const char *end = memchr(name, 0, (word_count(w) - 3) * sizeof(*w));
   return end ? w + 4 + (end - name) / sizeof(*w) : NULL;
}

static bool
record_varying_decoration(struct int64_varying *varying, SpvDecoration decoration,
                          unsigned count, const uint32_t *operands)
{
   switch (decoration) {
   case SpvDecorationLocation:
      if (count != 1 || varying->located)
         return false;
      varying->location = operands[0];
      varying->located = true;
      return true;
   case SpvDecorationComponent:
      if (count != 1 || operands[0] > 3)
         return false;
      varying->component = operands[0];
      return true;
   case SpvDecorationFlat:
      varying->flat = true;
      return true;
   case SpvDecorationInvariant:
      varying->invariant = true;
      return true;
   case SpvDecorationNoPerspective:
      varying->noperspective = true;
      return true;
   case SpvDecorationCentroid:
      varying->centroid = true;
      return true;
   case SpvDecorationSample:
      varying->sample = true;
      return true;
   default:
      return false;
   }
}

static unsigned
varying_span(const struct int64_shader *s, const struct int64_varying *varying)
{
   if (!varying->lanes)
      return native_varying_span(s, varying->type, varying->component);
   const unsigned last_slot = varying->component + 2 * (varying->lanes - 1);
   if ((varying->component % 2) || (varying->component && last_slot >= 4))
      return 0;
   return (last_slot / 4 + 1) * varying->elements;
}

static VkResult
prepare_varying_field(struct int64_shader *s, struct int64_varying *field)
{
   const unsigned span = varying_span(s, field);
   if (!field->located || !span || field->location > UINT32_MAX - (span - 1))
      return VK_ERROR_FEATURE_NOT_PRESENT;
   if (field->lanes) {
      uint32_t *pointer = field->storage == SpvStorageClassInput ?
         &s->varying_input_pointer : &s->varying_output_pointer;
      if (!*pointer)
         *pointer = new_id(s);
   }
   field->raw_count = field->lanes ? field->elements * field->lanes : 1;
   field->first_raw = s->next_id;
   for (unsigned i = 0; i < field->raw_count; i++)
      new_id(s);
   return s->status;
}

static bool
matching_varying_interfaces(const struct int64_shader *s, const struct int64_varying_entry *a,
                            const struct int64_varying_entry *b)
{
   const uint32_t *a_end = a->code + word_count(a->code);
   const uint32_t *b_end = b->code + word_count(b->code);
   for (const uint32_t *id = a->interfaces; id < a_end; id++) {
      if (!find_varying(s, *id))
         continue;
      const uint32_t *other = b->interfaces;
      while (other < b_end && *other != *id)
         other++;
      if (other == b_end)
         return false;
   }
   return true;
}

static VkResult
prepare_varyings(struct int64_shader *s, const uint32_t *code, const uint32_t *end)
{
   size_t entries = 0, count = 0;
   for (const uint32_t *w = code + 5; w < end; w += word_count(w)) {
      entries += opcode(w) == SpvOpEntryPoint;
      count += describe_varying(s, w, NULL);
   }
   if (!count)
      return VK_SUCCESS;

   s->varyings = calloc(count, sizeof(*s->varyings));
   s->varying_entries = calloc(entries, sizeof(*s->varying_entries));
   if (!s->varyings || (entries && !s->varying_entries))
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   for (const uint32_t *w = code + 5; w < end; w += word_count(w)) {
      struct int64_varying varying = { 0 };
      if (!describe_varying(s, w, &varying))
         continue;
      if (word_count(w) != 4)
         return VK_ERROR_FEATURE_NOT_PRESENT;
      struct int64_varying *stored = &s->varyings[s->varying_count++];
      *stored = varying;
      if (!stored->member_count)
         continue;
      if (!s->private_varying_pointers) {
         s->private_varying_pointers = calloc(s->bound, sizeof(*s->private_varying_pointers));
         if (!s->private_varying_pointers)
            return VK_ERROR_OUT_OF_HOST_MEMORY;
      }
      stored->members = calloc(stored->member_count, sizeof(*stored->members));
      if (!stored->members)
         return VK_ERROR_OUT_OF_HOST_MEMORY;
      const uint32_t *structure = def(s, stored->type);
      for (unsigned member = 0; member < stored->member_count; member++) {
         struct int64_varying *field = &stored->members[member];
         field->type = structure[2 + member];
         field->storage = stored->storage;
         if (!varying_shape(s, field->type, field) && !native_varying_span(s, field->type, 0))
            return VK_ERROR_FEATURE_NOT_PRESENT;
      }
   }
   qsort(s->varyings, count, sizeof(*s->varyings), compare_varying_ids);

   for (const uint32_t *w = code + 5; w < end; w += word_count(w)) {
      switch (opcode(w)) {
      case SpvOpDecorate:
      case SpvOpDecorateId:
      case SpvOpDecorateString: {
         struct int64_varying *varying = word_count(w) >= 2 ? find_varying(s, w[1]) : NULL;
         if (varying && (opcode(w) != SpvOpDecorate || word_count(w) < 3 ||
                         !record_varying_decoration(varying, w[2], word_count(w) - 3, w + 3)))
            return VK_ERROR_FEATURE_NOT_PRESENT;
         if (word_count(w) >= 2 && varying_block_type(s, w[1])) {
            if (opcode(w) != SpvOpDecorate || word_count(w) != 3 || w[2] != SpvDecorationBlock)
               return VK_ERROR_FEATURE_NOT_PRESENT;
            for (size_t i = 0; i < s->varying_count; i++) {
               if (s->varyings[i].member_count && s->varyings[i].type == w[1])
                  s->varyings[i].block = true;
            }
         }
         break;
      }
      case SpvOpMemberDecorate:
      case SpvOpMemberDecorateString:
         if (word_count(w) < 2 || !varying_block_type(s, w[1]))
            break;
         if (opcode(w) != SpvOpMemberDecorate || word_count(w) < 4)
            return VK_ERROR_FEATURE_NOT_PRESENT;
         for (size_t i = 0; i < s->varying_count; i++) {
            struct int64_varying *varying = &s->varyings[i];
            if (!varying->member_count || varying->type != w[1])
               continue;
            if (w[2] >= varying->member_count ||
                !record_varying_decoration(&varying->members[w[2]], w[3], word_count(w) - 4, w + 4))
               return VK_ERROR_FEATURE_NOT_PRESENT;
         }
         break;
      case SpvOpGroupDecorate:
      case SpvOpGroupMemberDecorate:
         for (unsigned i = 2; i < word_count(w); i += opcode(w) == SpvOpGroupDecorate ? 1 : 2) {
            if (find_varying(s, w[i]) || varying_block_type(s, w[i]))
               return VK_ERROR_FEATURE_NOT_PRESENT;
         }
         break;
      case SpvOpEntryPoint: {
         const uint32_t *interfaces = entry_interfaces(w);
         if (!interfaces)
            return VK_ERROR_FEATURE_NOT_PRESENT;
         for (const uint32_t *id = interfaces; id < w + word_count(w); id++) {
            const struct int64_varying *varying = find_varying(s, *id);
            if (!varying)
               continue;
            const SpvExecutionModel model = varying->storage == SpvStorageClassInput ?
               SpvExecutionModelFragment : SpvExecutionModelVertex;
            if (w[1] != model)
               return VK_ERROR_FEATURE_NOT_PRESENT;
         }
         const struct int64_varying_entry entry = { w, interfaces };
         for (size_t i = 0; i < s->varying_entry_count; i++) {
            const struct int64_varying_entry *first = &s->varying_entries[i];
            if (first->code[2] == w[2] &&
                (!matching_varying_interfaces(s, first, &entry) ||
                 !matching_varying_interfaces(s, &entry, first)))
               return VK_ERROR_FEATURE_NOT_PRESENT;
         }
         s->varying_entries[s->varying_entry_count++] = entry;
         break;
      }
      default:
         break;
      }
   }

   for (size_t i = 0; i < s->varying_count; i++) {
      struct int64_varying *varying = &s->varyings[i];
      if (!varying->member_count) {
         VkResult result = prepare_varying_field(s, varying);
         if (result != VK_SUCCESS)
            return result;
         continue;
      }
      if (!varying->block || varying->component)
         return VK_ERROR_FEATURE_NOT_PRESENT;
      uint32_t *pointer = varying->storage == SpvStorageClassInput ?
         &s->varying_input_pointer : &s->varying_output_pointer;
      if (!*pointer)
         *pointer = new_id(s);
      uint64_t next_location = varying->location;
      varying->first_raw = s->next_id;
      for (unsigned member = 0; member < varying->member_count; member++) {
         struct int64_varying *field = &varying->members[member];
         if (varying->located) {
            if (field->located || next_location > UINT32_MAX)
               return VK_ERROR_FEATURE_NOT_PRESENT;
            field->located = true;
            field->location = next_location;
         }
         field->flat |= varying->flat;
         field->invariant |= varying->invariant;
         field->noperspective |= varying->noperspective;
         field->centroid |= varying->centroid;
         field->sample |= varying->sample;
         VkResult result = prepare_varying_field(s, field);
         if (result != VK_SUCCESS)
            return result;
         next_location += varying_span(s, field);
         varying->raw_count += field->raw_count;
         if (varying->raw_count > UINT16_MAX - 3)
            return VK_ERROR_FEATURE_NOT_PRESENT;
      }
   }

   if (s->private_varying_pointers) {
      for (const uint32_t *w = code + 5; w < end; w += word_count(w)) {
         if (!varying_access_opcode(opcode(w)) || word_count(w) < 4 ||
             !varying_block_address(s, w[2]))
            continue;
         const uint32_t *pointer = def(s, w[1]);
         if (!pointer || opcode(pointer) != SpvOpTypePointer || word_count(pointer) != 4)
            continue;
         if (!varying_storage(pointer[2]) ||
             varying_shape(s, pointer[3], NULL) || varying_block_type(s, pointer[3]))
            continue;
         if (!s->private_varying_pointers[w[1]])
            s->private_varying_pointers[w[1]] = new_id(s);
      }
   }
   return s->status;
}

static bool
specialization_decoration(const uint32_t *w)
{
   return opcode(w) == SpvOpDecorate && word_count(w) == 4 && w[2] == SpvDecorationSpecId;
}

static bool
is_wide_spec_constant(const struct int64_shader *s, uint32_t target)
{
   const uint32_t *w = def(s, target);
   return w && opcode(w) == SpvOpSpecConstant && word_count(w) == 5 && int_type(s, w[1], 64);
}

static int
compare_spec_ids(const void *left, const void *right)
{
   const struct int64_spec_decoration *a = left, *b = right;
   return a->id > b->id ? 1 : a->id < b->id ? -1 : 0;
}

static int
compare_spec_targets(const void *left, const void *right)
{
   const struct int64_spec_decoration *a = left, *b = right;
   return a->target > b->target ? 1 : a->target < b->target ? -1 : 0;
}

static const struct int64_spec_decoration *
find_spec_target(const struct int64_shader *s, uint32_t target)
{
   if (!s->specialization_count)
      return NULL;
   const struct int64_spec_decoration key = { .target = target };
   return bsearch(&key, s->specializations, s->specialization_count,
                  sizeof(*s->specializations), compare_spec_targets);
}

static VkResult
prepare_specializations(struct int64_shader *s, const uint32_t *code, const uint32_t *end)
{
   size_t count = 0;
   bool any_wide = false;
   for (const uint32_t *w = code + 5; w < end; w += word_count(w)) {
      if (specialization_decoration(w)) {
         count++;
         any_wide |= is_wide_spec_constant(s, w[1]);
      }
   }
   if (!any_wide)
      return VK_SUCCESS;
   if (count > (SIZE_MAX - sizeof(*s->spec_map)) / sizeof(s->spec_map->ids[0]))
      return VK_ERROR_OUT_OF_HOST_MEMORY;

   s->specializations = calloc(count, sizeof(*s->specializations));
   s->spec_map = calloc(1, sizeof(*s->spec_map) + count * sizeof(s->spec_map->ids[0]));
   if (!s->specializations || !s->spec_map)
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   s->specialization_count = count;
   size_t i = 0;
   for (const uint32_t *w = code + 5; w < end; w += word_count(w)) {
      if (specialization_decoration(w)) {
         s->specializations[i++] = (struct int64_spec_decoration) {
            .target = w[1], .id = w[3], .split = is_wide_spec_constant(s, w[1]),
         };
      }
   }

   struct int64_spec_decoration *decl = s->specializations;
   qsort(decl, count, sizeof(*decl), compare_spec_ids);
   size_t occupied = 0;
   uint64_t next_id = 0;
   for (size_t first = 0; first < count;) {
      const uint32_t original = decl[first].id;
      size_t stop = first + 1;
      while (stop < count && decl[stop].id == original)
         stop++;

      const bool split = decl[first].split;
      for (size_t index = first + 1; index < stop; index++) {
         if (decl[index].split != split)
            return VK_ERROR_FEATURE_NOT_PRESENT;
      }
      struct int64_spec_id *map = &s->spec_map->ids[s->spec_map->count++];
      *map = (struct int64_spec_id){ .original = original, .split = split };
      if (split) {
         /* Allocate IDs outside the original module's complete SpecId set. */
         while (occupied < count && decl[occupied].id <= next_id) {
            if (decl[occupied].id == next_id)
               next_id++;
            occupied++;
         }
         if (next_id > UINT32_MAX)
            return VK_ERROR_FEATURE_NOT_PRESENT;
         map->high = next_id++;
         for (size_t index = first; index < stop; index++) {
            decl[index].high_id = map->high;
            decl[index].words.lo = new_id(s);
            decl[index].words.hi = new_id(s);
         }
      }
      first = stop;
   }

   qsort(decl, count, sizeof(*decl), compare_spec_targets);
   for (size_t i = 1; i < count; i++) {
      if (decl[i].split && decl[i].target == decl[i - 1].target)
         return VK_ERROR_FEATURE_NOT_PRESENT;
   }
   return s->status;
}

static uint32_t
constant(struct int64_shader *s, uint32_t value)
{
   uint32_t id = new_id(s);
   EMIT(s, Constant, s->u32, id, value);
   return id;
}

static uint32_t
binary(struct int64_shader *s, SpvOp op, uint32_t type, uint32_t a, uint32_t b)
{
   uint32_t id = new_id(s);
   const uint32_t words[] = { op | (5u << 16), type, id, a, b };
   emit_instruction(s, words, 5);
   return id;
}

static uint32_t
extract_component(struct int64_shader *s, uint32_t type, uint32_t id, uint32_t index)
{
   uint32_t result = new_id(s);
   EMIT(s, CompositeExtract, type, result, id, index);
   return result;
}

static uint32_t
extract(struct int64_shader *s, uint32_t id, uint32_t word)
{
   return extract_component(s, s->u32, id, word);
}

static uint32_t
pack(struct int64_shader *s, struct words64 value)
{
   uint32_t id = new_id(s);
   EMIT(s, CompositeConstruct, s->pair, id, value.lo, value.hi);
   return id;
}

static struct words64
unpack(struct int64_shader *s, uint32_t id)
{
   struct words64 value;
   value.lo = extract(s, id, 0);
   value.hi = extract(s, id, 1);
   return value;
}

static uint32_t
select_word(struct int64_shader *s, uint32_t condition, uint32_t yes, uint32_t no)
{
   uint32_t id = new_id(s);
   EMIT(s, Select, s->u32, id, condition, yes, no);
   return id;
}

static struct words64
select_pair(struct int64_shader *s, uint32_t condition, struct words64 yes, struct words64 no)
{
   struct words64 value;
   value.lo = select_word(s, condition, yes.lo, no.lo);
   value.hi = select_word(s, condition, yes.hi, no.hi);
   return value;
}

static uint32_t
pair_less(struct int64_shader *s, struct words64 a, struct words64 b)
{
   uint32_t high_less = binary(s, SpvOpULessThan, s->boolean, a.hi, b.hi);
   uint32_t high_same = binary(s, SpvOpIEqual, s->boolean, a.hi, b.hi);
   uint32_t low_less = binary(s, SpvOpULessThan, s->boolean, a.lo, b.lo);
   uint32_t same_high_low_less = binary(s, SpvOpLogicalAnd, s->boolean, high_same, low_less);
   return binary(s, SpvOpLogicalOr, s->boolean, high_less, same_high_low_less);
}

static struct words64
add_sub(struct int64_shader *s, struct words64 a, struct words64 b, SpvOp op)
{
   struct words64 value;
   value.lo = binary(s, op, s->u32, a.lo, b.lo);
   uint32_t check_a = op == SpvOpIAdd ? value.lo : a.lo;
   uint32_t check_b = op == SpvOpIAdd ? a.lo : b.lo;
   uint32_t carry = binary(s, SpvOpULessThan, s->boolean, check_a, check_b);
   uint32_t adjustment = select_word(s, carry, s->one, s->zero);
   uint32_t high = binary(s, op, s->u32, a.hi, b.hi);
   value.hi = binary(s, op, s->u32, high, adjustment);
   return value;
}

static struct words64
specialized_product(struct int64_shader *s, uint32_t a, uint32_t b)
{
   /* OpUMulExtended is unavailable in a specialization expression. */
   uint32_t half = constant(s, 16);
   uint32_t mask = constant(s, 0xffff);
   uint32_t a0 = binary(s, SpvOpBitwiseAnd, s->u32, a, mask);
   uint32_t a1 = binary(s, SpvOpShiftRightLogical, s->u32, a, half);
   uint32_t b0 = binary(s, SpvOpBitwiseAnd, s->u32, b, mask);
   uint32_t b1 = binary(s, SpvOpShiftRightLogical, s->u32, b, half);
   uint32_t p00 = binary(s, SpvOpIMul, s->u32, a0, b0);
   uint32_t p01 = binary(s, SpvOpIMul, s->u32, a0, b1);
   uint32_t p10 = binary(s, SpvOpIMul, s->u32, a1, b0);
   uint32_t p11 = binary(s, SpvOpIMul, s->u32, a1, b1);
   uint32_t carry = binary(s, SpvOpShiftRightLogical, s->u32, p00, half);
   uint32_t cross = binary(s, SpvOpIAdd, s->u32, p10, carry);
   uint32_t cross_lo = binary(s, SpvOpBitwiseAnd, s->u32, cross, mask);
   uint32_t cross_hi = binary(s, SpvOpShiftRightLogical, s->u32, cross, half);
   cross_lo = binary(s, SpvOpIAdd, s->u32, cross_lo, p01);
   carry = binary(s, SpvOpShiftRightLogical, s->u32, cross_lo, half);
   struct words64 product;
   product.lo = binary(s, SpvOpIMul, s->u32, a, b);
   product.hi = binary(s, SpvOpIAdd, s->u32, p11, cross_hi);
   product.hi = binary(s, SpvOpIAdd, s->u32, product.hi, carry);
   return product;
}

static struct words64
multiply(struct int64_shader *s, struct words64 a, struct words64 b)
{
   struct words64 value;
   if (s->specialization_expression) {
      value = specialized_product(s, a.lo, b.lo);
   } else {
      uint32_t product = binary(s, SpvOpUMulExtended, s->product, a.lo, b.lo);
      value = unpack(s, product);
   }
   uint32_t first_cross = binary(s, SpvOpIMul, s->u32, a.lo, b.hi);
   uint32_t second_cross = binary(s, SpvOpIMul, s->u32, a.hi, b.lo);
   uint32_t cross = binary(s, SpvOpIAdd, s->u32, first_cross, second_cross);
   value.hi = binary(s, SpvOpIAdd, s->u32, value.hi, cross);
   return value;
}

static struct words64
shift_in_bit(struct int64_shader *s, struct words64 a, uint32_t bit)
{
   uint32_t carry = binary(s, SpvOpShiftRightLogical, s->u32, a.lo, s->shift_mask);
   uint32_t lo = binary(s, SpvOpShiftLeftLogical, s->u32, a.lo, s->one);
   uint32_t hi = binary(s, SpvOpShiftLeftLogical, s->u32, a.hi, s->one);
   struct words64 value;
   value.lo = binary(s, SpvOpBitwiseOr, s->u32, lo, bit);
   value.hi = binary(s, SpvOpBitwiseOr, s->u32, hi, carry);
   return value;
}

static void
division_step(struct int64_shader *s, struct words64 d,
              struct words64 *q, struct words64 *r)
{
   /*
    * Shift each dividend bit into the partial remainder, most-significant
    * first. The running quotient replaces the dividend as its bits leave q.
    * At iteration k the remainder is bounded by the k-bit dividend prefix.
    */
   uint32_t leading = binary(s, SpvOpShiftRightLogical, s->u32, q->hi, s->shift_mask);
   const struct words64 trial = shift_in_bit(s, *r, leading);
   const struct words64 subtracted = add_sub(s, trial, d, SpvOpISub);
   uint32_t too_small = pair_less(s, trial, d);
   uint32_t digit = select_word(s, too_small, s->zero, s->one);
   *q = shift_in_bit(s, *q, digit);
   *r = select_pair(s, too_small, trial, subtracted);
}

static void
return_division(struct int64_shader *s, uint32_t quotient, uint32_t remainder)
{
   uint32_t result = new_id(s);
   EMIT(s, CompositeConstruct, s->div_result_type, result, quotient, remainder);
   EMIT(s, ReturnValue, result);
}

static void
emit_division_function(struct int64_shader *s)
{
   uint32_t n = new_id(s), d = new_id(s);
   uint32_t entry = new_id(s), fast = new_id(s), slow = new_id(s);
   uint32_t loop = new_id(s), body = new_id(s), cont = new_id(s), end = new_id(s);
   uint32_t step = new_id(s), q = new_id(s), r = new_id(s);
   uint32_t next_step = new_id(s), next_q = new_id(s), next_r = new_id(s);

   EMIT(s, Function, s->div_result_type, s->div_function, SpvFunctionControlInlineMask, s->div_function_type);
   EMIT(s, FunctionParameter, s->pair, n);
   EMIT(s, FunctionParameter, s->pair, d);
   EMIT(s, Label, entry);
   const struct words64 numerator = unpack(s, n);
   const struct words64 divisor = unpack(s, d);
   uint32_t high = binary(s, SpvOpBitwiseOr, s->u32, numerator.hi, divisor.hi);
   uint32_t fit32 = binary(s, SpvOpIEqual, s->boolean, high, s->zero);
   uint32_t nonzero = binary(s, SpvOpINotEqual, s->boolean, divisor.lo, s->zero);
   uint32_t fast_path = binary(s, SpvOpLogicalAnd, s->boolean, fit32, nonzero);
   EMIT(s, SelectionMerge, slow, SpvSelectionControlMaskNone);
   EMIT(s, BranchConditional, fast_path, fast, slow);

   EMIT(s, Label, fast);
   uint32_t q32 = binary(s, SpvOpUDiv, s->u32, numerator.lo, divisor.lo);
   uint32_t r32 = binary(s, SpvOpUMod, s->u32, numerator.lo, divisor.lo);
   uint32_t q_fast = pack(s, (struct words64){ q32, s->zero });
   uint32_t r_fast = pack(s, (struct words64){ r32, s->zero });
   return_division(s, q_fast, r_fast);

   EMIT(s, Label, slow);
   EMIT(s, Branch, loop);
   EMIT(s, Label, loop);
   EMIT(s, Phi, s->u32, step, s->zero, slow, next_step, cont);
   EMIT(s, Phi, s->pair, q, n, slow, next_q, cont);
   EMIT(s, Phi, s->pair, r, s->zero_pair, slow, next_r, cont);
   uint32_t more = binary(s, SpvOpULessThan, s->boolean, step, s->double_word_bits);
   EMIT(s, LoopMerge, end, cont, SpvLoopControlDontUnrollMask);
   EMIT(s, BranchConditional, more, body, end);

   EMIT(s, Label, body);
   struct words64 quotient = unpack(s, q);
   struct words64 remainder = unpack(s, r);
   division_step(s, divisor, &quotient, &remainder);
   EMIT(s, CompositeConstruct, s->pair, next_q, quotient.lo, quotient.hi);
   EMIT(s, CompositeConstruct, s->pair, next_r, remainder.lo, remainder.hi);
   EMIT(s, Branch, cont);
   EMIT(s, Label, cont);
   EMIT(s, IAdd, s->u32, next_step, step, s->one);
   EMIT(s, Branch, loop);
   EMIT(s, Label, end);
   return_division(s, q, r);
   EMIT(s, FunctionEnd);
}

static bool
division_opcode(SpvOp op)
{
   return op == SpvOpUDiv || op == SpvOpSDiv || op == SpvOpUMod || op == SpvOpSRem || op == SpvOpSMod;
}

static struct words64
conditional_negate(struct int64_shader *s, uint32_t condition, struct words64 value)
{
   struct words64 negative = add_sub(s, (struct words64){ s->zero, s->zero }, value, SpvOpISub);
   return select_pair(s, condition, negative, value);
}

static struct words64
divide(struct int64_shader *s, SpvOp op, uint32_t a, uint32_t b)
{
   const uint32_t original_a = a, original_b = b;
   const bool signed_op = op == SpvOpSDiv || op == SpvOpSRem || op == SpvOpSMod;
   const bool quotient = op == SpvOpSDiv || op == SpvOpUDiv;
   struct words64 divisor = {0};
   uint32_t negative_a = 0, different_signs = 0;

   if (signed_op) {
      const struct words64 dividend = unpack(s, a);
      divisor = unpack(s, b);
      negative_a = binary(s, SpvOpUGreaterThanEqual, s->boolean, dividend.hi, s->sign_bit);
      uint32_t negative_b = binary(s, SpvOpUGreaterThanEqual, s->boolean, divisor.hi, s->sign_bit);
      different_signs = binary(s, SpvOpLogicalNotEqual, s->boolean, negative_a, negative_b);
      a = pack(s, conditional_negate(s, negative_a, dividend));
      b = pack(s, conditional_negate(s, negative_b, divisor));
   }

   struct words64 value;
   if (s->specialization_expression) {
      struct int64_spec_division *division = &s->spec_division;
      /* Adjacent quotient and remainder expressions can share all 64 steps. */
      if (division->a != original_a || division->b != original_b ||
          division->signed_operands != signed_op) {
         /* Specialization expressions have no function calls or control flow. */
         struct words64 q = unpack(s, a), r = { s->zero, s->zero };
         const struct words64 d = unpack(s, b);
         for (unsigned bit = 0; bit < 64; bit++)
            division_step(s, d, &q, &r);
         *division = (struct int64_spec_division){ original_a, original_b, signed_op, q, r };
      }
      value = quotient ? division->quotient : division->remainder;
   } else {
      uint32_t div_result = new_id(s);
      EMIT(s, FunctionCall, s->div_result_type, div_result, s->div_function, a, b);
      uint32_t result = new_id(s);
      EMIT(s, CompositeExtract, s->pair, result, div_result, quotient ? 0 : 1);
      value = unpack(s, result);
   }

   if (signed_op)
      value = conditional_negate(s, quotient ? different_signs : negative_a, value);

   /* A nonzero signed modulus follows the sign of the divisor. */
   if (op == SpvOpSMod) {
      uint32_t bits = binary(s, SpvOpBitwiseOr, s->u32, value.lo, value.hi);
      uint32_t nonzero = binary(s, SpvOpINotEqual, s->boolean, bits, s->zero);
      uint32_t correct = binary(s, SpvOpLogicalAnd, s->boolean, nonzero, different_signs);
      const struct words64 adjusted = add_sub(s, value, divisor, SpvOpIAdd);
      value = select_pair(s, correct, adjusted, value);
   }
   return value;
}

static struct words64
shift(struct int64_shader *s, struct words64 a, uint32_t count, SpvOp op)
{
   uint32_t n = binary(s, SpvOpBitwiseAnd, s->u32, count, s->shift_mask);
   uint32_t neg = binary(s, SpvOpISub, s->u32, s->zero, n);
   uint32_t inv = binary(s, SpvOpBitwiseAnd, s->u32, neg, s->shift_mask);
   uint32_t nonzero = binary(s, SpvOpINotEqual, s->boolean, n, s->zero);
   uint32_t large = binary(s, SpvOpUGreaterThanEqual, s->boolean, count, s->word_bits);
   struct words64 value;

   /* Guard the cross-word term at multiples of 32. All shifts use counts < 32. */
   if (op == SpvOpShiftLeftLogical) {
      uint32_t lo = binary(s, op, s->u32, a.lo, n);
      uint32_t hi = binary(s, op, s->u32, a.hi, n);
      uint32_t transfer = binary(s, SpvOpShiftRightLogical, s->u32, a.lo, inv);
      transfer = select_word(s, nonzero, transfer, s->zero);
      hi = binary(s, SpvOpBitwiseOr, s->u32, hi, transfer);
      value.lo = select_word(s, large, s->zero, lo);
      value.hi = select_word(s, large, lo, hi);
   } else {
      uint32_t hi = binary(s, op, s->u32, a.hi, n);
      uint32_t lo = binary(s, SpvOpShiftRightLogical, s->u32, a.lo, n);
      uint32_t transfer = binary(s, SpvOpShiftLeftLogical, s->u32, a.hi, inv);
      transfer = select_word(s, nonzero, transfer, s->zero);
      lo = binary(s, SpvOpBitwiseOr, s->u32, lo, transfer);
      uint32_t fill = s->zero;
      if (op == SpvOpShiftRightArithmetic)
         fill = binary(s, op, s->u32, a.hi, s->shift_mask);
      value.lo = select_word(s, large, hi, lo);
      value.hi = select_word(s, large, fill, hi);
   }
   return value;
}

/* The operands of signed high-word comparisons are biased across the sign bit. */
static uint32_t
compare(struct int64_shader *s, SpvOp op, uint32_t lhs, uint32_t rhs)
{
   struct words64 a = unpack(s, lhs);
   struct words64 b = unpack(s, rhs);

   if (op == SpvOpIEqual || op == SpvOpINotEqual) {
      uint32_t high = binary(s, op, s->boolean, a.hi, b.hi);
      uint32_t low = binary(s, op, s->boolean, a.lo, b.lo);
      return binary(s, op == SpvOpIEqual ? SpvOpLogicalAnd : SpvOpLogicalOr, s->boolean, high, low);
   }

   const bool signed_cmp = op == SpvOpSLessThan || op == SpvOpSLessThanEqual ||
                           op == SpvOpSGreaterThan || op == SpvOpSGreaterThanEqual;
   const bool greater = op == SpvOpSGreaterThan || op == SpvOpUGreaterThan ||
                        op == SpvOpSGreaterThanEqual || op == SpvOpUGreaterThanEqual;
   const bool inclusive = op == SpvOpSLessThanEqual || op == SpvOpULessThanEqual ||
                          op == SpvOpSGreaterThanEqual || op == SpvOpUGreaterThanEqual;
   if (signed_cmp) {
      a.hi = binary(s, SpvOpBitwiseXor, s->u32, a.hi, s->sign_bit);
      b.hi = binary(s, SpvOpBitwiseXor, s->u32, b.hi, s->sign_bit);
   }

   /* <= is !(b < a), while >= is !(a < b). */
   uint32_t less = greater != inclusive ? pair_less(s, b, a) : pair_less(s, a, b);
   if (!inclusive)
      return less;
   uint32_t result = new_id(s);
   EMIT(s, LogicalNot, s->boolean, result, less);
   return result;
}

static void
copy_bits(struct int64_shader *s, uint32_t type, uint32_t result, uint32_t value,
          uint32_t value_type)
{
   if (type == value_type) {
      EMIT(s, CopyObject, type, result, value);
   } else if (s->specialization_expression &&
              (type == s->u32 || int_type(s, type, 32)) &&
              (value_type == s->u32 || int_type(s, value_type, 32))) {
      /* The widths match, and OpIAdd can change the declared signedness. */
      EMIT(s, IAdd, type, result, value, s->zero);
   } else {
      EMIT(s, Bitcast, type, result, value);
   }
}

static uint32_t
lowered_scalar_type(const struct int64_shader *s, uint32_t type)
{
   return int_type(s, type, 64) ? s->pair : type;
}

static void
replace_scalar_type(struct int64_shader *s, const uint32_t *w, unsigned first, unsigned end)
{
   append(s, w, first);
   for (unsigned i = first; i < end; i++) {
      uint32_t id = lowered_scalar_type(s, w[i]);
      append(s, &id, 1);
   }
   append(s, w + end, word_count(w) - end);
}

static uint32_t
function_type_id(const struct int64_shader *s, uint32_t id)
{
   const uint32_t *w = def(s, id);
   return w && opcode(w) == SpvOpTypeFunction ? w[1] : id;
}

struct function_signature {
   const struct int64_shader *shader;
   const uint32_t *code;
};

static int
compare_function_signatures(const void *left, const void *right)
{
   const struct function_signature *a = left, *b = right;
   unsigned count = word_count(a->code);
   if (count != word_count(b->code))
      return count < word_count(b->code) ? -1 : 1;

   for (unsigned i = 2; i < count; i++) {
      uint32_t first = lowered_scalar_type(a->shader, a->code[i]);
      uint32_t second = lowered_scalar_type(b->shader, b->code[i]);
      if (first != second)
         return first < second ? -1 : 1;
   }
   return 0;
}

static VkResult
deduplicate_function_types(struct int64_shader *s, const uint32_t *start, const uint32_t *end)
{
   unsigned count = 0;
   bool changes = false;
   for (const uint32_t *w = start; w < end; w += word_count(w)) {
      if (opcode(w) != SpvOpTypeFunction)
         continue;
      if (word_count(w) < 3)
         return VK_ERROR_FEATURE_NOT_PRESENT;
      count++;
      for (unsigned i = 2; i < word_count(w); i++)
         changes |= int_type(s, w[i], 64);
   }
   if (!changes || count < 2)
      return VK_SUCCESS;

   struct function_signature *signatures = calloc(count, sizeof(*signatures));
   if (!signatures)
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   unsigned next = 0;
   for (const uint32_t *w = start; w < end; w += word_count(w)) {
      if (opcode(w) == SpvOpTypeFunction)
         signatures[next++] = (struct function_signature){ s, w };
   }

   /*
    * Signed and unsigned scalars now use the same type. A signature can also
    * match an original uvec2 signature. Keep the first declaration in each
    * group so the functions can still refer to a previously declared type.
    */
   qsort(signatures, count, sizeof(*signatures), compare_function_signatures);
   for (unsigned first = 0, stop; first < count; first = stop) {
      const uint32_t *canonical = signatures[first].code;
      for (stop = first + 1; stop < count &&
           !compare_function_signatures(&signatures[first], &signatures[stop]); stop++) {
         if (signatures[stop].code < canonical)
            canonical = signatures[stop].code;
      }
      for (unsigned i = first; i < stop; i++)
         s->defs[signatures[i].code[1]] = canonical;
   }
   free(signatures);
   return VK_SUCCESS;
}

static uint32_t
index_word(struct int64_shader *s, uint32_t id, uint32_t type)
{
   if (type == s->u32)
      return id;
   if (int_type(s, type, 64))
      return extract(s, id, 0);
   if (!int_type(s, type, 32))
      return 0;
   uint32_t result = new_id(s);
   copy_bits(s, s->u32, result, id, type);
   return result;
}

static bool
lower_scalar_arithmetic(struct int64_shader *s, SpvOp op, uint32_t result,
                        const uint32_t *args, unsigned argc, uint32_t source_type)
{
   struct words64 value;

   switch (op) {
   case SpvOpUConvert:
   case SpvOpSConvert:
      if (argc != 1 || !int_type(s, source_type, 32))
         return false;
      value.lo = index_word(s, args[0], source_type);
      value.hi = op == SpvOpSConvert ?
         binary(s, SpvOpShiftRightArithmetic, s->u32, value.lo, s->shift_mask) : s->zero;
      break;
   case SpvOpSelect: {
      if (argc != 3)
         return false;
      const struct words64 yes = unpack(s, args[1]);
      const struct words64 no = unpack(s, args[2]);
      value = select_pair(s, args[0], yes, no);
      break;
   }
   case SpvOpSNegate:
      if (argc != 1)
         return false;
      value = add_sub(s, (struct words64){ s->zero, s->zero }, unpack(s, args[0]), SpvOpISub);
      break;
   case SpvOpUDiv:
   case SpvOpSDiv:
   case SpvOpUMod:
   case SpvOpSRem:
   case SpvOpSMod:
      if (argc != 2)
         return false;
      value = divide(s, op, args[0], args[1]);
      break;
   case SpvOpIAdd:
   case SpvOpISub:
   case SpvOpIMul: {
      if (argc != 2)
         return false;
      const struct words64 a = unpack(s, args[0]);
      const struct words64 b = unpack(s, args[1]);
      value = op == SpvOpIMul ? multiply(s, a, b) : add_sub(s, a, b, op);
      break;
   }
   case SpvOpShiftLeftLogical:
   case SpvOpShiftRightLogical:
   case SpvOpShiftRightArithmetic: {
      if (argc != 2)
         return false;
      uint32_t amount = index_word(s, args[1], source_type);
      if (!amount)
         return false;
      value = shift(s, unpack(s, args[0]), amount, op);
      break;
   }
   case SpvOpBitwiseOr:
   case SpvOpBitwiseXor:
   case SpvOpBitwiseAnd: {
      if (argc != 2)
         return false;
      const uint32_t words[] = { op | (5u << 16), s->pair, result, args[0], args[1] };
      emit_instruction(s, words, 5);
      return true;
   }
   case SpvOpNot:
      if (argc != 1)
         return false;
      EMIT(s, Not, s->pair, result, args[0]);
      return true;
   default:
      return false;
   }

   EMIT(s, CompositeConstruct, s->pair, result, value.lo, value.hi);
   return true;
}

static uint32_t
vector_component(struct int64_shader *s, uint32_t val, unsigned i)
{
   const uint32_t *type = vector_type(s, type_of(s, val));
   if (!type)
      return val; /* OpSelect also accepts a scalar condition. */
   uint32_t component_type = int_type(s, type[2], 64) ? s->pair : type[2];
   return extract_component(s, component_type, val, i);
}

static void
construct_composite(struct int64_shader *s, uint32_t type, uint32_t result,
                 const uint32_t *components, unsigned lanes)
{
   SpvOp op = s->specialization_expression ? SpvOpSpecConstantComposite : SpvOpCompositeConstruct;
   const uint32_t header[] = { op | ((3u + lanes) << 16), type, result };
   append(s, header, 3);
   append(s, components, lanes);
}

static bool
lower_vector_extract(struct int64_shader *s, const uint32_t *w)
{
   if (word_count(w) != 5)
      return false;
   const unsigned lanes = wide_vector_size(s, type_of(s, w[3]));
   uint32_t index = index_word(s, w[4], type_of(s, w[4]));
   if (!index || lanes < 2 || lanes > 4)
      return false;

   struct words64 value = unpack(s, vector_component(s, w[3], 0));
   for (unsigned i = 1; i < lanes; i++) {
      uint32_t match = binary(s, SpvOpIEqual, s->boolean, index, s->vector_indices[i]);
      struct words64 component = unpack(s, vector_component(s, w[3], i));
      value = select_pair(s, match, component, value);
   }
   EMIT(s, CompositeConstruct, s->pair, w[2], value.lo, value.hi);
   return true;
}

static bool
lower_vector_insert(struct int64_shader *s, const uint32_t *w, unsigned lanes)
{
   if (word_count(w) != 6)
      return false;
   uint32_t index = index_word(s, w[5], type_of(s, w[5]));
   if (!index)
      return false;
   const struct words64 replacement = unpack(s, w[4]);
   uint32_t components[4];
   for (unsigned i = 0; i < lanes; i++) {
      uint32_t match = binary(s, SpvOpIEqual, s->boolean, index, s->vector_indices[i]);
      struct words64 old = unpack(s, vector_component(s, w[3], i));
      components[i] = pack(s, select_pair(s, match, replacement, old));
   }
   construct_composite(s, w[1], w[2], components, lanes);
   return true;
}

static bool
lower_vector_construct(struct int64_shader *s, const uint32_t *w, unsigned lanes)
{
   uint32_t components[4];
   unsigned written = 0;
   for (unsigned i = 3; i < word_count(w); i++) {
      unsigned src_lanes = wide_vector_size(s, type_of(s, w[i]));
      if (!src_lanes)
         src_lanes = 1;
      if (src_lanes > lanes - written)
         return false;
      for (unsigned j = 0; j < src_lanes; j++)
         components[written++] = vector_component(s, w[i], j);
   }
   if (written != lanes)
      return false;
   construct_composite(s, w[1], w[2], components, lanes);
   return true;
}

static bool
lower_vector_shuffle(struct int64_shader *s, const uint32_t *w, unsigned lanes)
{
   if (word_count(w) != 5 + lanes)
      return false;
   const unsigned first = wide_vector_size(s, type_of(s, w[3]));
   const unsigned second = wide_vector_size(s, type_of(s, w[4]));
   uint32_t components[4];
   for (unsigned i = 0; i < lanes; i++) {
      const uint32_t index = w[5 + i];
      if (index == UINT32_MAX) {
         components[i] = new_id(s);
         EMIT(s, Undef, s->pair, components[i]);
      } else {
         if (index >= first + second)
            return false;
         components[i] = index < first ? vector_component(s, w[3], index) :
                                         vector_component(s, w[4], index - first);
      }
   }
   construct_composite(s, w[1], w[2], components, lanes);
   return true;
}

static bool
lower_vector_bitcast(struct int64_shader *s, const uint32_t *w, unsigned lanes)
{
   if (word_count(w) != 4)
      return false;
   const uint32_t *type = vector_type(s, type_of(s, w[3]));
   if (!type)
      return false;
   uint32_t components[4];
   if (wide_vector_size(s, type[1]) == lanes) {
      for (unsigned i = 0; i < lanes; i++)
         components[i] = vector_component(s, w[3], i);
   } else if (lanes == 2 && type[3] == 4 && int_type(s, type[2], 32)) {
      for (unsigned i = 0; i < lanes; i++) {
         uint32_t lo = vector_component(s, w[3], 2 * i);
         uint32_t hi = vector_component(s, w[3], 2 * i + 1);
         struct words64 value = { index_word(s, lo, type[2]), index_word(s, hi, type[2]) };
         components[i] = pack(s, value);
      }
   } else {
      return false;
   }
   construct_composite(s, w[1], w[2], components, lanes);
   return true;
}

static bool
lower_vector_arithmetic(struct int64_shader *s, const uint32_t *w, unsigned lanes)
{
   const unsigned count = word_count(w);
   const SpvOp op = opcode(w);
   if (count < 4 || count > 6)
      return false;

   const uint32_t *src = vector_type(s, type_of(s, w[count == 5 ? 4 : 3]));
   const uint32_t src_type = src ? src[2] : 0;
   uint32_t components[4];
   for (unsigned i = 0; i < lanes; i++) {
      uint32_t args[3];
      for (unsigned arg = 3; arg < count; arg++)
         args[arg - 3] = vector_component(s, w[arg], i);
      components[i] = new_id(s);
      if (!lower_scalar_arithmetic(s, op, components[i], args, count - 3, src_type))
         return false;
   }
   construct_composite(s, w[1], w[2], components, lanes);
   return true;
}

static bool
lower_vector_value(struct int64_shader *s, const uint32_t *w, unsigned lanes)
{
   if (lanes < 2 || lanes > 4)
      return false;
   switch (opcode(w)) {
   case SpvOpVectorInsertDynamic:
      return lower_vector_insert(s, w, lanes);
   case SpvOpVectorShuffle:
      return lower_vector_shuffle(s, w, lanes);
   case SpvOpCompositeConstruct:
      return lower_vector_construct(s, w, lanes);
   case SpvOpBitcast:
      return lower_vector_bitcast(s, w, lanes);
   case SpvOpLoad:
   case SpvOpConstantNull:
   case SpvOpConstantComposite:
   case SpvOpSpecConstantComposite:
   case SpvOpCompositeExtract:
   case SpvOpCompositeInsert:
   case SpvOpCopyObject:
   case SpvOpFunctionParameter:
   case SpvOpFunctionCall:
   case SpvOpPhi:
   case SpvOpUndef:
      emit_instruction(s, w, word_count(w));
      return true;
   default:
      return lower_vector_arithmetic(s, w, lanes);
   }
}

static bool
lower_vector_compare(struct int64_shader *s, const uint32_t *w, unsigned lanes)
{
   const uint32_t *result = vector_type(s, w[1]);
   if (lanes > 4 || !result || result[2] != s->boolean || result[3] != lanes)
      return false;
   uint32_t components[4];
   for (unsigned i = 0; i < lanes; i++) {
      uint32_t lhs = vector_component(s, w[3], i);
      uint32_t rhs = vector_component(s, w[4], i);
      components[i] = compare(s, opcode(w), lhs, rhs);
   }
   construct_composite(s, w[1], w[2], components, lanes);
   return true;
}

static bool
lower_vector_narrow(struct int64_shader *s, const uint32_t *w, unsigned lanes, bool bitcast)
{
   const uint32_t *result = vector_type(s, w[1]);
   if (!result || !int_type(s, result[2], 32) || lanes > 4)
      return false;
   if (bitcast ? (lanes != 2 || result[3] != 4) : result[3] != lanes)
      return false;

   uint32_t components[4];
   for (unsigned i = 0; i < lanes; i++) {
      uint32_t component = vector_component(s, w[3], i);
      const unsigned words = bitcast ? 2 : 1;
      for (unsigned word = 0; word < words; word++) {
         uint32_t id = extract(s, component, word);
         if (result[2] != s->u32) {
            uint32_t converted = new_id(s);
            copy_bits(s, result[2], converted, id, s->u32);
            id = converted;
         }
         components[i * words + word] = id;
      }
   }
   construct_composite(s, w[1], w[2], components, result[3]);
   return true;
}

static bool
lower_value(struct int64_shader *s, const uint32_t *w)
{
   const SpvOp op = opcode(w);
   const unsigned count = word_count(w);
   struct words64 value;

   switch (op) {
   case SpvOpSpecConstant: {
      if (count != 5)
         return false;
      const struct int64_spec_decoration *decl = find_spec_target(s, w[2]);
      if (decl && decl->split) {
         EMIT(s, SpecConstant, s->u32, decl->words.lo, w[3]);
         EMIT(s, SpecConstant, s->u32, decl->words.hi, w[4]);
         EMIT(s, SpecConstantComposite, s->pair, w[2], decl->words.lo, decl->words.hi);
         return true;
      }
      /* Without a SpecId, an integer specialization always uses its default. */
      value.lo = constant(s, w[3]);
      value.hi = constant(s, w[4]);
      EMIT(s, ConstantComposite, s->pair, w[2], value.lo, value.hi);
      return true;
   }
   case SpvOpConstant:
      if (count != 5)
         return false;
      value.lo = constant(s, w[3]);
      value.hi = constant(s, w[4]);
      EMIT(s, ConstantComposite, s->pair, w[2], value.lo, value.hi);
      return true;
   case SpvOpConstantNull:
      if (count != 3)
         return false;
      EMIT(s, ConstantNull, s->pair, w[2]);
      return true;
   case SpvOpCopyObject:
   case SpvOpUndef:
   case SpvOpPhi:
   case SpvOpLoad:
   case SpvOpFunctionParameter:
   case SpvOpFunctionCall:
   case SpvOpCompositeExtract:
      if (s->specialization_expression) {
         if (op != SpvOpCompositeExtract || count < 5)
            return false;
         emit_spec_op(s, op, s->pair, w[2], w + 3, count - 3);
         return true;
      }
      replace_scalar_type(s, w, 1, 2);
      return true;
   case SpvOpConvertPtrToU:
      if (count != 4 || !pointer_vector_bitcast(s) || !physical_pointer(s, type_of(s, w[3])))
         return false;
      EMIT(s, Bitcast, s->pair, w[2], w[3]);
      return true;
   case SpvOpBitcast:
      if (count != 4)
         return false;
      if (is_wide(s, w[3])) {
         EMIT(s, CopyObject, s->pair, w[2], w[3]);
      } else if (pair_type(s, type_of(s, w[3]))) {
         copy_bits(s, s->pair, w[2], w[3], type_of(s, w[3]));
      } else if (pointer_vector_bitcast(s) && physical_pointer(s, type_of(s, w[3]))) {
         EMIT(s, Bitcast, s->pair, w[2], w[3]);
      } else {
         return false;
      }
      return true;
   case SpvOpVectorExtractDynamic:
      return lower_vector_extract(s, w);
   default:
      if (count < 4)
         return false;
      return lower_scalar_arithmetic(s, op, w[2], w + 3, count - 3,
                                     type_of(s, w[count == 5 ? 4 : 3]));
   }
}

static bool
scalar_block_storage_class(SpvStorageClass storage)
{
   switch (storage) {
   case SpvStorageClassUniform:
   case SpvStorageClassStorageBuffer:
   case SpvStorageClassPushConstant:
   case SpvStorageClassPhysicalStorageBuffer:
      return true;
   default:
      return false;
   }
}

static bool
memory_storage_class(SpvStorageClass storage)
{
   return storage == SpvStorageClassFunction || storage == SpvStorageClassPrivate ||
          storage == SpvStorageClassWorkgroup || scalar_block_storage_class(storage);
}

static void
decorate_varying_field(struct int64_shader *s, const struct int64_varying *field)
{
   const unsigned elements = field->lanes ? field->elements : 1;
   const unsigned lanes = field->lanes ? field->lanes : 1;
   const unsigned locations_per_element = (field->component + 2 * lanes + 3) / 4;
   for (unsigned element = 0; element < elements; element++) {
      for (unsigned lane = 0; lane < lanes; lane++) {
         /* Each array element starts at its own location. */
         const unsigned slot = field->component + 2 * lane;
         const uint32_t raw = field->first_raw + element * lanes + lane;
         const uint32_t location = field->location + element * locations_per_element + slot / 4;
         EMIT(s, Decorate, raw, SpvDecorationLocation, location);
         if (field->lanes || field->component)
            EMIT(s, Decorate, raw, SpvDecorationComponent, slot % 4);
         if (field->flat)
            EMIT(s, Decorate, raw, SpvDecorationFlat);
         if (field->invariant)
            EMIT(s, Decorate, raw, SpvDecorationInvariant);
         if (field->noperspective)
            EMIT(s, Decorate, raw, SpvDecorationNoPerspective);
         if (field->centroid)
            EMIT(s, Decorate, raw, SpvDecorationCentroid);
         if (field->sample)
            EMIT(s, Decorate, raw, SpvDecorationSample);
      }
   }
}

static void
decorate_varyings(struct int64_shader *s)
{
   for (size_t i = 0; i < s->varying_count; i++) {
      const struct int64_varying *varying = &s->varyings[i];
      if (!varying->member_count)
         decorate_varying_field(s, varying);
      for (unsigned member = 0; member < varying->member_count; member++)
         decorate_varying_field(s, &varying->members[member]);
   }
}

static bool
lower_varying_entry(struct int64_shader *s, const uint32_t *w)
{
   const unsigned count = word_count(w);
   if (!s->varying_count) {
      append(s, w, count);
      return true;
   }
   const uint32_t *interfaces = entry_interfaces(w);
   if (!interfaces)
      return false;
   /* SPIR-V 1.4+ also lists the private globals used by an entry point. */
   const bool retain_private = s->version >= 0x00010400;
   unsigned extra = 0;
   for (const uint32_t *id = interfaces; id < w + count; id++) {
      const struct int64_varying *varying = find_varying(s, *id);
      if (varying) {
         extra += varying->raw_count - !retain_private;
         if (count + extra > UINT16_MAX)
            return false;
      }
   }
   const uint32_t head = SpvOpEntryPoint | ((count + extra) << 16);
   append(s, &head, 1);
   append(s, w + 1, interfaces - w - 1);
   for (const uint32_t *id = interfaces; id < w + count; id++) {
      const struct int64_varying *varying = find_varying(s, *id);
      if (varying) {
         for (unsigned i = 0; i < varying->raw_count; i++) {
            const uint32_t raw = varying->first_raw + i;
            append(s, &raw, 1);
         }
      }
      if (!varying || retain_private)
         append(s, id, 1);
   }
   return true;
}

static void
declare_varying_field(struct int64_shader *s, const struct int64_varying *field)
{
   uint32_t raw_pointer;
   if (field->lanes) {
      raw_pointer = field->storage == SpvStorageClassInput ?
         s->varying_input_pointer : s->varying_output_pointer;
   } else {
      raw_pointer = new_id(s);
      EMIT(s, TypePointer, raw_pointer, field->storage, field->type);
   }
   for (unsigned i = 0; i < field->raw_count; i++)
      EMIT(s, Variable, raw_pointer, field->first_raw + i, field->storage);
}

static void
declare_varying(struct int64_shader *s, const struct int64_varying *varying, uint32_t pointer)
{
   if (!varying->member_count)
      declare_varying_field(s, varying);
   for (unsigned member = 0; member < varying->member_count; member++)
      declare_varying_field(s, &varying->members[member]);
   EMIT(s, Variable, pointer, varying->id, SpvStorageClassPrivate);
}

static uint32_t
copy_varying_field(struct int64_shader *s, const struct int64_varying *varying, uint32_t value)
{
   if (!varying->lanes) {
      if (varying->storage == SpvStorageClassInput) {
         value = new_id(s);
         EMIT(s, Load, varying->type, value, varying->first_raw);
      } else {
         EMIT(s, Store, varying->first_raw, value);
      }
      return value;
   }

   uint32_t scalar;
   uint32_t *values = &scalar;
   uint32_t *arrays = NULL;
   if (varying->array_depth) {
      values = malloc((varying->elements + varying->array_depth) * sizeof(*values));
      if (!values) {
         s->status = VK_ERROR_OUT_OF_HOST_MEMORY;
         return 0;
      }
      arrays = values + varying->elements;
      uint32_t type = varying->type;
      for (unsigned dim = 0; dim < varying->array_depth; dim++) {
         arrays[dim] = type;
         type = def(s, type)[2];
      }
   }

   if (varying->storage == SpvStorageClassInput) {
      for (unsigned element = 0; element < varying->elements; element++) {
         uint32_t components[4];
         for (unsigned lane = 0; lane < varying->lanes; lane++) {
            components[lane] = new_id(s);
            const uint32_t raw = varying->first_raw + element * varying->lanes + lane;
            EMIT(s, Load, s->pair, components[lane], raw);
         }
         values[element] = components[0];
         if (varying->lanes > 1) {
            values[element] = new_id(s);
            construct_composite(s, varying->element_type, values[element], components, varying->lanes);
         }
      }
      /* Rebuild the original arrays from the innermost dimension outwards. */
      unsigned count = varying->elements;
      for (unsigned dim = varying->array_depth; dim > 0; dim--) {
         const uint32_t type = arrays[dim - 1];
         const unsigned length = varying_array_length(s, def(s, type));
         count /= length;
         for (unsigned i = 0; i < count; i++) {
            const uint32_t value = new_id(s);
            construct_composite(s, type, value, values + i * length, length);
            values[i] = value;
         }
      }
      value = values[0];
   } else {
      values[0] = value;
      unsigned count = 1;
      for (unsigned dim = 0; dim < varying->array_depth; dim++) {
         const uint32_t *array = def(s, arrays[dim]);
         const uint32_t type = lowered_scalar_type(s, array[2]);
         const unsigned length = varying_array_length(s, array);
         /* Expand backwards so the unexpanded parent values stay intact. */
         for (unsigned i = count; i > 0; i--) {
            const uint32_t parent = values[i - 1];
            for (unsigned j = 0; j < length; j++)
               values[(i - 1) * length + j] = extract_component(s, type, parent, j);
         }
         count *= length;
      }
      for (unsigned element = 0; element < varying->elements; element++) {
         for (unsigned lane = 0; lane < varying->lanes; lane++) {
            const uint32_t component = varying->lanes == 1 ? values[element] :
               extract_component(s, s->pair, values[element], lane);
            const uint32_t raw = varying->first_raw + element * varying->lanes + lane;
            EMIT(s, Store, raw, component);
         }
      }
   }
   if (arrays)
      free(values);
   return value;
}

static void
copy_varying(struct int64_shader *s, const struct int64_varying *varying)
{
   if (varying->storage == SpvStorageClassInput) {
      uint32_t value;
      if (varying->member_count) {
         uint32_t *members = malloc(varying->member_count * sizeof(*members));
         if (!members) {
            s->status = VK_ERROR_OUT_OF_HOST_MEMORY;
            return;
         }
         for (unsigned i = 0; i < varying->member_count; i++)
            members[i] = copy_varying_field(s, &varying->members[i], 0);
         value = new_id(s);
         construct_composite(s, varying->type, value, members, varying->member_count);
         free(members);
      } else {
         value = copy_varying_field(s, varying, 0);
      }
      EMIT(s, Store, varying->id, value);
   } else {
      const uint32_t value = new_id(s);
      EMIT(s, Load, lowered_scalar_type(s, varying->type), value, varying->id);
      if (!varying->member_count)
         copy_varying_field(s, varying, value);
      for (unsigned i = 0; i < varying->member_count; i++) {
         const struct int64_varying *field = &varying->members[i];
         const uint32_t type = lowered_scalar_type(s, field->type);
         copy_varying_field(s, field, extract_component(s, type, value, i));
      }
   }
}

static void
copy_entry_varyings(struct int64_shader *s, const struct int64_varying_entry *entry)
{
   const uint32_t *end = entry->code + word_count(entry->code);
   for (const uint32_t *id = entry->interfaces; id < end; id++) {
      const struct int64_varying *varying = find_varying(s, *id);
      if (varying)
         copy_varying(s, varying);
   }
}

static void
lower_varying_function_step(struct int64_shader *s, const uint32_t *w)
{
   const SpvOp op = opcode(w);
   if (op == SpvOpFunction && word_count(w) >= 3) {
      s->current_varying_entry = NULL;
      s->varying_input_phase = INT64_INPUT_DONE;
      for (size_t i = 0; i < s->varying_entry_count; i++) {
         const struct int64_varying_entry *entry = &s->varying_entries[i];
         if (entry->code[2] != w[2])
            continue;
         s->current_varying_entry = entry;
         if (entry->code[1] == SpvExecutionModelFragment)
            s->varying_input_phase = INT64_INPUT_BEFORE_LABEL;
         break;
      }
      return;
   }

   const struct int64_varying_entry *entry = s->current_varying_entry;
   if (!entry)
      return;
   if (op == SpvOpFunctionEnd) {
      s->current_varying_entry = NULL;
      s->varying_input_phase = INT64_INPUT_DONE;
   } else if (s->varying_input_phase == INT64_INPUT_BEFORE_LABEL && op == SpvOpLabel) {
      s->varying_input_phase = INT64_INPUT_AFTER_LABEL;
   } else if (s->varying_input_phase == INT64_INPUT_AFTER_LABEL &&
              op != SpvOpVariable && op != SpvOpLine && op != SpvOpNoLine) {
      copy_entry_varyings(s, entry);
      s->varying_input_phase = INT64_INPUT_DONE;
   } else if (entry->code[1] == SpvExecutionModelVertex && op == SpvOpReturn) {
      copy_entry_varyings(s, entry);
   }
}

static bool
lower_memory_type(struct int64_shader *s, const uint32_t *w, unsigned first, unsigned end)
{
   /*
    * Keep the aggregate IDs, decorations and subtype identities. The pair has
    * the same occupied size and Vulkan base/extended alignment as the scalar.
    */
   uint8_t layout = 0;
   for (unsigned i = first; i < end; i++)
      layout |= remapped_layout(s, w[i]);
   s->memory_types[w[1]] = layout;
   if (opcode(w) == SpvOpTypePointer) {
      const bool block = varying_block_type(s, w[3]);
      if (block && !varying_storage(w[2]) && w[2] != SpvStorageClassPrivate &&
          w[2] != SpvStorageClassFunction)
         return false;
      if (s->private_varying_pointers && s->private_varying_pointers[w[1]])
         EMIT(s, TypePointer, s->private_varying_pointers[w[1]], SpvStorageClassPrivate, w[3]);
      if (varying_storage(w[2]) && s->varying_count &&
          (block || varying_shape(s, w[3], NULL))) {
         EMIT(s, TypePointer, w[1], SpvStorageClassPrivate, lowered_scalar_type(s, w[3]));
         return true;
      }
      if (layout && !memory_storage_class(w[2]))
         return false;
      if (layout & INT64_VECTOR_LAYOUT) {
         const bool local = w[2] == SpvStorageClassFunction || w[2] == SpvStorageClassPrivate;
         const bool scalar_block = s->scalar_block_layout && scalar_block_storage_class(w[2]);
         if (!local && !scalar_block)
            return false;
      }
   }
   replace_scalar_type(s, w, first, end);
   return true;
}

static bool lower_instruction(struct int64_shader *s, const uint32_t *w);

static bool
lower_specialization_expression(struct int64_shader *s, const uint32_t *w)
{
   const unsigned count = word_count(w);
   if (count < 5 || s->specialization_expression || w[3] == SpvOpSpecConstantOp)
      return false;

   /* Composite indices and shuffle selectors are literals, not IDs. */
   unsigned id_end = count;
   if (w[3] == SpvOpCompositeExtract)
      id_end = 5;
   if (w[3] == SpvOpCompositeInsert || w[3] == SpvOpVectorShuffle)
      id_end = 6;
   if (id_end > count)
      return false;
   bool affected = affected_type(s, w[1]);
   for (unsigned i = 4; !affected && i < id_end; i++)
      affected = affected_value(s, w[i]);
   if (!affected) {
      append(s, w, count);
      return true;
   }

   uint32_t *plain = malloc((count - 1) * sizeof(*plain));
   if (!plain) {
      s->status = VK_ERROR_OUT_OF_HOST_MEMORY;
      return false;
   }
   plain[0] = ((count - 1) << 16) | w[3];
   plain[1] = w[1];
   plain[2] = w[2];
   memcpy(plain + 3, w + 4, (count - 4) * sizeof(*plain));
   s->specialization_expression = true;
   bool success = lower_instruction(s, plain);
   s->specialization_expression = false;
   free(plain);
   return success;
}

static bool
lower_instruction(struct int64_shader *s, const uint32_t *w)
{
   const SpvOp op = opcode(w);
   const unsigned count = word_count(w);
   bool result, type;
   if (op == SpvOpEntryPoint)
      return lower_varying_entry(s, w);
   if (op == SpvOpVariable && count >= 4) {
      const struct int64_varying *varying = find_varying(s, w[2]);
      if (varying) {
         declare_varying(s, varying, w[1]);
         return true;
      }
   }
   if (op == SpvOpSpecConstantOp)
      return lower_specialization_expression(s, w);
   if (op == SpvOpFunction) {
      if (count != 5)
         return false;
      EMIT(s, Function, lowered_scalar_type(s, w[1]), w[2], w[3], function_type_id(s, w[4]));
      return true;
   }
   SpvHasResultAndType(op, &result, &type);
   if (type) {
      if (int_type(s, w[1], 64))
         return lower_value(s, w);
      unsigned lanes = wide_vector_size(s, w[1]);
      if (lanes)
         return lower_vector_value(s, w, lanes);
   }

   switch (op) {
   case SpvOpCapability:
      if (count == 2 && w[1] == SpvCapabilityInt64)
         return true;
      if (count == 2 && w[1] == SpvCapabilityInt64Atomics)
         return false;
      break;
   case SpvOpTypeInt:
      if (count == 4 && (w[2] == 64 || w[1] == s->u32))
         return true;
      break;
   case SpvOpTypeBool:
      if (w[1] == s->boolean)
         return true;
      break;
   case SpvOpTypeVector: {
      if (w[1] == s->pair)
         return true;
      if (count != 4)
         return false;
      if (int_type(s, w[2], 64)) {
         const unsigned lanes = w[3];
         if (lanes < 2 || lanes > 4)
            return false;
         s->memory_types[w[1]] = INT64_VECTOR_LAYOUT;
         EMIT(s, TypeArray, w[1], s->pair, s->vector_indices[lanes]);
         return true;
      }
      break;
   }
   case SpvOpTypeArray:
      if (count != 4 || is_wide(s, w[3]))
         return false;
      return lower_memory_type(s, w, 2, 3);
   case SpvOpTypeRuntimeArray:
      return count == 3 && lower_memory_type(s, w, 2, 3);
   case SpvOpTypeStruct:
      return lower_memory_type(s, w, 2, count);
   case SpvOpTypePointer:
      return count == 4 && lower_memory_type(s, w, 3, 4);
   case SpvOpTypeFunction:
      if (function_type_id(s, w[1]) == w[1])
         replace_scalar_type(s, w, 2, count);
      return true;
   case SpvOpName:
      if (count >= 3 && (int_type(s, w[1], 64) || function_type_id(s, w[1]) != w[1]))
         return true;
      break;
   case SpvOpIEqual:
   case SpvOpINotEqual:
   case SpvOpUGreaterThan:
   case SpvOpSGreaterThan:
   case SpvOpUGreaterThanEqual:
   case SpvOpSGreaterThanEqual:
   case SpvOpULessThan:
   case SpvOpSLessThan:
   case SpvOpULessThanEqual:
   case SpvOpSLessThanEqual:
      if (count == 5 && is_wide(s, w[3])) {
         uint32_t cmp = compare(s, op, w[3], w[4]);
         EMIT(s, CopyObject, w[1], w[2], cmp);
         return true;
      }
      if (count == 5) {
         unsigned lanes = wide_vector_size(s, type_of(s, w[3]));
         if (lanes)
            return lower_vector_compare(s, w, lanes);
      }
      break;
   case SpvOpSConvert:
   case SpvOpUConvert:
      if (count == 4 && is_wide(s, w[3])) {
         if (!int_type(s, w[1], 32))
            return false;
         uint32_t lo = extract(s, w[3], 0);
         copy_bits(s, w[1], w[2], lo, s->u32);
         return true;
      }
      if (count == 4) {
         unsigned lanes = wide_vector_size(s, type_of(s, w[3]));
         if (lanes)
            return lower_vector_narrow(s, w, lanes, false);
      }
      break;
   case SpvOpBitcast:
      if (count == 4 && is_wide(s, w[3])) {
         if (!pair_type(s, w[1]) && !(pointer_vector_bitcast(s) && physical_pointer(s, w[1])))
            return false;
         copy_bits(s, w[1], w[2], w[3], s->pair);
         return true;
      }
      if (count == 4) {
         unsigned lanes = wide_vector_size(s, type_of(s, w[3]));
         if (lanes)
            return lower_vector_narrow(s, w, lanes, true);
      }
      if (count == 4 && (physical_pointer(s, w[1]) || physical_pointer(s, type_of(s, w[3])))) {
         append(s, w, count);
         return true;
      }
      break;
   case SpvOpConvertUToPtr:
      if (count == 4 && physical_pointer(s, w[1])) {
         if (is_wide(s, w[3])) {
            if (!pointer_vector_bitcast(s))
               return false;
            EMIT(s, Bitcast, w[1], w[2], w[3]);
         } else {
            append(s, w, count);
         }
         return true;
      }
      break;
   default:
      break;
   }

   if (varying_access_opcode(op) && count >= 4 && s->private_varying_pointers &&
       w[1] < s->bound && s->private_varying_pointers[w[1]] &&
       varying_block_address(s, w[2])) {
      if (op != SpvOpCopyObject) {
         for (unsigned i = 4; i < count; i++)
            if (is_wide(s, w[i]))
               return false;
      }
      const uint32_t header[] = { w[0], s->private_varying_pointers[w[1]] };
      append(s, header, 2);
      append(s, w + 2, count - 2);
      return true;
   }

   switch (op) {
   case SpvOpAccessChain:
   case SpvOpInBoundsAccessChain:
   case SpvOpPtrAccessChain:
   case SpvOpInBoundsPtrAccessChain:
      for (unsigned i = 4; i < count; i++) {
         if (is_wide(s, w[i]))
            return false;
      }
      break;
   case SpvOpCopyMemorySized:
      if (count < 4 || is_wide(s, w[3]))
         return false;
      break;
   case SpvOpMemberDecorate:
      if (count >= 2 && varying_block_type(s, w[1]))
         return true;
      break;
   case SpvOpDecorate:
      if (count >= 2 && (find_varying(s, w[1]) || varying_block_type(s, w[1])))
         return true;
      if (specialization_decoration(w)) {
         const struct int64_spec_decoration *decl = find_spec_target(s, w[1]);
         if (decl && decl->split) {
            EMIT(s, Decorate, decl->words.lo, SpvDecorationSpecId, decl->id);
            EMIT(s, Decorate, decl->words.hi, SpvDecorationSpecId, decl->high_id);
            return true;
         }
      }
      /* IDs of layout types are preserved, unlike those of scalar types. */
      if (count < 3 || int_type(s, w[1], 64) || is_wide(s, w[1]) ||
          function_type_id(s, w[1]) != w[1])
         return false;
      break;
   case SpvOpCapability:
   case SpvOpExtension:
   case SpvOpExtInstImport:
   case SpvOpMemoryModel:
   case SpvOpExecutionMode:
   case SpvOpSource:
   case SpvOpSourceContinued:
   case SpvOpSourceExtension:
   case SpvOpName:
   case SpvOpMemberName:
   case SpvOpString:
   case SpvOpLine:
   case SpvOpTypeInt:
   case SpvOpTypeFloat:
   case SpvOpTypeVector:
   case SpvOpTypeOpaque:
   case SpvOpModuleProcessed:
   case SpvOpConstant:
   case SpvOpSpecConstant:
      /* These instructions have no operands that need scalar-type remapping. */
      break;
   case SpvOpArrayLength:
   case SpvOpCompositeConstruct:
   case SpvOpCompositeExtract:
   case SpvOpCompositeInsert:
   case SpvOpConstantComposite:
   case SpvOpConstantNull:
   case SpvOpConvertPtrToU:
   case SpvOpCopyLogical:
   case SpvOpCopyMemory:
   case SpvOpCopyObject:
   case SpvOpFunctionCall:
   case SpvOpFunctionParameter:
   case SpvOpLoad:
   case SpvOpPhi:
   case SpvOpReturnValue:
   case SpvOpSelect:
   case SpvOpSpecConstantComposite:
   case SpvOpStore:
   case SpvOpUndef:
   case SpvOpVariable:
      /* The original operand IDs and any embedded memory access flags still apply. */
      break;
   default:
      /*
       * Reference to an affected type or value outside the handled operations
       * needs its own lowering.
       * Unknown literals matching those IDs may also cause rejection.
       */
      for (unsigned i = 1; i < count; i++) {
         if (affected_type(s, w[i]) || affected_value(s, w[i]) ||
             function_type_id(s, w[i]) != w[i])
            return false;
      }
      break;
   }
   emit_instruction(s, w, count);
   return true;
}

static bool
annotation_opcode(SpvOp op)
{
   switch (op) {
   case SpvOpDecorate:
   case SpvOpDecorateId:
   case SpvOpDecorateString:
   case SpvOpMemberDecorate:
   case SpvOpMemberDecorateString:
   case SpvOpDecorationGroup:
   case SpvOpGroupDecorate:
   case SpvOpGroupMemberDecorate:
      return true;
   default:
      return false;
   }
}

VkResult
vn_int64_lower(const VkShaderModuleCreateInfo *source, bool scalar_block_layout,
               VkShaderModuleCreateInfo *lowered, struct vn_int64_spec_map **spec_map)
{
   if (spec_map)
      *spec_map = NULL;

   const uint32_t *code = source->pCode;
   if (!code || source->codeSize < 5 * sizeof(*code) ||
       source->codeSize % sizeof(*code) || code[0] != SpvMagicNumber)
      return VK_ERROR_FEATURE_NOT_PRESENT;

   const uint32_t *end = code + source->codeSize / sizeof(*code);
   const uint32_t *annotations = NULL;
   const uint32_t *declarations = NULL;
   bool int64 = false;
   for (const uint32_t *w = code + 5; w < end; w += word_count(w)) {
      const unsigned count = word_count(w);
      const SpvOp op = opcode(w);
      if (!count || count > end - w)
         return VK_ERROR_FEATURE_NOT_PRESENT;
      if (op == SpvOpCapability && count == 2 && w[1] == SpvCapabilityInt64)
         int64 = true;
      if (!annotations && annotation_opcode(op))
         annotations = w;
      if (!declarations && op >= SpvOpTypeVoid && op <= SpvOpTypeForwardPointer)
         declarations = w;
   }
   if (!int64)
      return VK_NOT_READY;

   const uint32_t bound = code[3];
   if (!declarations || bound == 0 || bound > 0x3fffff)
      return VK_ERROR_FEATURE_NOT_PRESENT;

   struct int64_shader s = {
      .bound = bound,
      .next_id = bound,
      .version = code[1],
      .scalar_block_layout = scalar_block_layout && annotations,
      .status = VK_SUCCESS,
   };
   s.defs = calloc(bound, sizeof(*s.defs));
   s.memory_types = calloc(bound, sizeof(*s.memory_types));
   if (!s.defs || !s.memory_types) {
      free(s.defs);
      free(s.memory_types);
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   }

   for (const uint32_t *w = code + 5; w < end; w += word_count(w)) {
      bool result, type;
      SpvHasResultAndType(opcode(w), &result, &type);
      if (result) {
         unsigned pos = type ? 2 : 1;
         if (word_count(w) <= pos || !w[pos] || w[pos] >= bound || s.defs[w[pos]]) {
            s.status = VK_ERROR_FEATURE_NOT_PRESENT;
            goto done;
         }
         s.defs[w[pos]] = w;
      }
      if (opcode(w) == SpvOpTypeBool)
         s.boolean = w[1];
      if (opcode(w) == SpvOpTypeInt && word_count(w) == 4 && w[2] == 32 && w[3] == 0)
         s.u32 = w[1];
   }

   if (!s.u32)
      s.u32 = new_id(&s);
   bool needs_division = false, needs_vector_indices = false, needs_specialization = false;
   for (const uint32_t *w = declarations; w < end; w += word_count(w)) {
      const SpvOp op = opcode(w);
      if (op == SpvOpTypeVector && word_count(w) == 4) {
         if (!s.pair && w[2] == s.u32 && w[3] == 2)
            s.pair = w[1];
         needs_vector_indices |= int_type(&s, w[2], 64);
      }
      if (division_opcode(op) && word_count(w) == 5 &&
          (int_type(&s, w[1], 64) || wide_vector_size(&s, w[1])))
         needs_division = true;
      if (op == SpvOpSpecConstantOp)
         needs_specialization = true;
   }
   if (!s.pair)
      s.pair = new_id(&s);
   if (s.status != VK_SUCCESS)
      goto done;
   s.status = deduplicate_function_types(&s, declarations, end);
   if (s.status != VK_SUCCESS)
      goto done;
   s.status = prepare_specializations(&s, code, end);
   if (s.status != VK_SUCCESS)
      goto done;
   s.status = prepare_varyings(&s, code, end);
   if (s.status != VK_SUCCESS)
      goto done;
   if (!s.boolean)
      s.boolean = new_id(&s);
   s.product = new_id(&s);
   if (needs_division) {
      s.div_result_type = new_id(&s);
      s.div_function_type = new_id(&s);
      s.div_function = new_id(&s);
   }
   append(&s, code, 5);

   for (const uint32_t *w = code + 5; w < end; w += word_count(w)) {
      if (w == annotations)
         decorate_varyings(&s);
      if (w == annotations && s.scalar_block_layout && needs_vector_indices) {
         /*
          * Preserve the original vector byte extent and every enclosing Offset
          * and ArrayStride. Scalar block layout admits the 8-byte lane stride,
          * including in a uniform block and before the tail of a vec3 member.
          */
         for (const uint32_t *t = declarations; t < end; t += word_count(t)) {
            if (opcode(t) == SpvOpTypeVector && word_count(t) == 4 && int_type(&s, t[2], 64))
               EMIT(&s, Decorate, t[1], SpvDecorationArrayStride, 8);
         }
      }
      if (w == declarations) {
         EMIT(&s, TypeInt, s.u32, 32, 0);
         EMIT(&s, TypeBool, s.boolean);
         EMIT(&s, TypeVector, s.pair, s.u32, 2);
         if (s.varying_input_pointer)
            EMIT(&s, TypePointer, s.varying_input_pointer, SpvStorageClassInput, s.pair);
         if (s.varying_output_pointer)
            EMIT(&s, TypePointer, s.varying_output_pointer, SpvStorageClassOutput, s.pair);
         EMIT(&s, TypeStruct, s.product, s.u32, s.u32);
         if (needs_division) {
            EMIT(&s, TypeStruct, s.div_result_type, s.pair, s.pair);
            EMIT(&s, TypeFunction, s.div_function_type, s.div_result_type, s.pair, s.pair);
            s.zero_pair = new_id(&s);
            EMIT(&s, ConstantNull, s.pair, s.zero_pair);
            s.double_word_bits = constant(&s, 64);
         }
         s.zero = constant(&s, 0);
         s.one = constant(&s, 1);
         s.shift_mask = constant(&s, 31);
         s.word_bits = constant(&s, 32);
         s.sign_bit = constant(&s, 0x80000000u);
         if (needs_specialization) {
            s.true_value = new_id(&s);
            EMIT(&s, ConstantTrue, s.boolean, s.true_value);
         }
         if (needs_vector_indices) {
            s.vector_indices[0] = s.zero;
            s.vector_indices[1] = s.one;
            for (unsigned i = 2; i < 5; i++)
               s.vector_indices[i] = constant(&s, i);
         }
      }
      if (s.status != VK_SUCCESS)
         break;
      if (s.varying_count)
         lower_varying_function_step(&s, w);
      if (!lower_instruction(&s, w)) {
         if (s.status == VK_SUCCESS)
            s.status = VK_ERROR_FEATURE_NOT_PRESENT;
         break;
      }
   }
   if (s.status == VK_SUCCESS && needs_division)
      emit_division_function(&s);

done:
   free(s.varying_entries);
   free(s.private_varying_pointers);
   for (size_t i = 0; i < s.varying_count; i++)
      free(s.varyings[i].members);
   free(s.varyings);
   free(s.specializations);
   free(s.memory_types);
   free(s.defs);
   if (s.status != VK_SUCCESS) {
      free(s.spec_map);
      free(s.code);
      return s.status;
   }
   s.code[3] = s.next_id;
   *lowered = *source;
   lowered->pCode = s.code;
   lowered->codeSize = s.size * sizeof(*s.code);
   if (spec_map) {
      *spec_map = s.spec_map;
   } else {
      free(s.spec_map);
   }
   return VK_SUCCESS;
}

const VkShaderModuleCreateInfo *
vn_int64_inline_module(const VkPipelineShaderStageCreateInfo *stage)
{
   if (stage->module != VK_NULL_HANDLE)
      return NULL;
   for (const VkBaseInStructure *node = stage->pNext; node; node = node->pNext) {
      if (node->sType == VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO)
         return (const VkShaderModuleCreateInfo *)node;
   }
   return NULL;
}

static bool
replace_inline_module(VkPipelineShaderStageCreateInfo *stage,
                      const VkShaderModuleCreateInfo *source,
                      struct vn_int64_stage_rewrite *shader)
{
   const VkBaseInStructure *prefix[2];
   unsigned count = 0;
   const VkBaseInStructure *stop = (const VkBaseInStructure *)source;
   /* The other prefix nodes are ignored by the Venus stage encoder. */
   for (const VkBaseInStructure *node = stage->pNext; node != stop; node = node->pNext) {
      if (node->sType == VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO ||
          node->sType == VK_STRUCTURE_TYPE_PIPELINE_ROBUSTNESS_CREATE_INFO_EXT) {
         if (count == sizeof(prefix) / sizeof(prefix[0]))
            return false;
         prefix[count++] = node;
      }
   }

   /* Copy the forwarded prefix back to front and share the original suffix. */
   void *head = &shader->module;
   while (count) {
      const VkBaseInStructure *node = prefix[--count];
      switch (node->sType) {
      case VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO:
         if (shader->subgroup_size.sType)
            return false;
         shader->subgroup_size = *(const VkPipelineShaderStageRequiredSubgroupSizeCreateInfo *)node;
         shader->subgroup_size.pNext = head;
         head = &shader->subgroup_size;
         break;
      case VK_STRUCTURE_TYPE_PIPELINE_ROBUSTNESS_CREATE_INFO_EXT:
         if (shader->robustness.sType)
            return false;
         shader->robustness = *(const VkPipelineRobustnessCreateInfoEXT *)node;
         shader->robustness.pNext = head;
         head = &shader->robustness;
         break;
      default:
         break;
      }
   }
   stage->pNext = head;
   return true;
}

static int
compare_spec_map_ids(const void *left, const void *right)
{
   const uint32_t key = *(const uint32_t *)left;
   const struct int64_spec_id *entry = right;
   return key > entry->original ? 1 : key < entry->original ? -1 : 0;
}

static const struct int64_spec_id *
find_spec_id(const struct vn_int64_spec_map *map, uint32_t id)
{
   return bsearch(&id, map->ids, map->count, sizeof(map->ids[0]), compare_spec_map_ids);
}

struct int64_stage_spec {
   VkSpecializationInfo info;
   VkSpecializationMapEntry entries[];
};

static VkResult
rewrite_specialization(const VkSpecializationInfo *source, const struct vn_int64_spec_map *map,
                       VkSpecializationInfo **specialization)
{
   uint32_t count = 0;
   size_t data_size = 0;
   for (uint32_t i = 0; i < source->mapEntryCount; i++) {
      const VkSpecializationMapEntry *entry = &source->pMapEntries[i];
      const struct int64_spec_id *id = find_spec_id(map, entry->constantID);
      if (!id)
         continue;

      if (entry->offset >= source->dataSize || entry->size > source->dataSize - entry->offset ||
          (id->split && entry->size != sizeof(uint64_t)))
         return VK_ERROR_FEATURE_NOT_PRESENT;
      const unsigned add = id->split ? 2 : 1;
      if (add > UINT32_MAX - count || entry->size > SIZE_MAX - data_size ||
          data_size > UINT32_MAX - (id->split ? 4 : 0))
         return VK_ERROR_OUT_OF_HOST_MEMORY;
      count += add;
      data_size += entry->size;
   }

   /* Unknown original IDs must not apply to any newly allocated high ID. */
   if (!count)
      return VK_SUCCESS;
   if (data_size > SIZE_MAX - sizeof(struct int64_stage_spec) ||
       count > (SIZE_MAX - sizeof(struct int64_stage_spec) - data_size) / sizeof(VkSpecializationMapEntry))
      return VK_ERROR_OUT_OF_HOST_MEMORY;

   struct int64_stage_spec *spec = malloc(sizeof(*spec) + count * sizeof(spec->entries[0]) + data_size);
   if (!spec)
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   uint8_t *data = (uint8_t *)(spec->entries + count);
   spec->info = (VkSpecializationInfo) {
      .mapEntryCount = count, .pMapEntries = spec->entries, .dataSize = data_size, .pData = data,
   };

   uint32_t next = 0;
   size_t offset = 0;
   for (uint32_t i = 0; i < source->mapEntryCount; i++) {
      const VkSpecializationMapEntry *entry = &source->pMapEntries[i];
      const struct int64_spec_id *id = find_spec_id(map, entry->constantID);
      if (!id)
         continue;
      const uint8_t *value = (const uint8_t *)source->pData + entry->offset;
      if (id->split) {
         uint64_t wide;
         memcpy(&wide, value, sizeof(wide));
         const uint32_t words[] = { (uint32_t)wide, (uint32_t)(wide >> 32) };
         memcpy(data + offset, words, sizeof(words));
         spec->entries[next++] = (VkSpecializationMapEntry){ id->original, offset, sizeof(words[0]) };
         spec->entries[next++] = (VkSpecializationMapEntry){ id->high, offset + 4, sizeof(words[1]) };
      } else {
         memcpy(data + offset, value, entry->size);
         spec->entries[next++] = (VkSpecializationMapEntry){ id->original, offset, entry->size };
      }
      offset += entry->size;
   }
   *specialization = &spec->info;
   return VK_SUCCESS;
}

VkResult
vn_shader_rewrite_module(const VkShaderModuleCreateInfo *source,
                         struct vn_shader_rewrite_options options,
                         VkShaderModuleCreateInfo *module,
                         struct vn_int64_spec_map **spec_map)
{
   VkShaderModuleCreateInfo current = { 0 };
   VkResult result = VK_NOT_READY;
   if (options.int64) {
      result = vn_int64_lower(source, options.scalar_block_layout, &current, spec_map);
      if (result != VK_SUCCESS && result != VK_NOT_READY)
         return result;
   }
   if (options.tess_isoline) {
      VkShaderModuleCreateInfo isoline;
      const enum vn_tess_isoline_domain domain = options.tess_isoline_from_evaluation
         ? VN_TESS_ISOLINE_PAIRED : VN_TESS_ISOLINE_DECLARED;
      VkResult fixed = vn_tess_isoline_lower(result == VK_SUCCESS ? &current : source, domain, &isoline);
      if (fixed != VK_NOT_READY) {
         free((void *)current.pCode);
         if (fixed != VK_SUCCESS) {
            if (options.int64 && spec_map) {
               free(*spec_map);
               *spec_map = NULL;
            }
            return fixed;
         }
         current = isoline;
         result = VK_SUCCESS;
      }
   }
   if (options.geometry_clip_distances) {
      VkShaderModuleCreateInfo seeded;
      VkResult seed_result = vn_geometry_clip_seed(result == VK_SUCCESS ? &current : source,
                                                  options.geometry_clip_distances, &seeded);
      if (seed_result != VK_NOT_READY) {
         free((void *)current.pCode);
         if (seed_result != VK_SUCCESS) {
            if (options.int64 && spec_map) {
               free(*spec_map);
               *spec_map = NULL;
            }
            return seed_result;
         }
         current = seeded;
         result = VK_SUCCESS;
      }
   }
   if (options.viewport_mapping) {
      VkShaderModuleCreateInfo mapped;
      const VkResult map_result = vn_viewport_lower(result == VK_SUCCESS ? &current : source,
                                                    options.viewport_set, 0, &mapped);
      free((void *)current.pCode);
      if (map_result != VK_SUCCESS) {
         if (options.int64 && spec_map) {
            free(*spec_map);
            *spec_map = NULL;
         }
         return map_result;
      }
      current = mapped;
      result = VK_SUCCESS;
   }
   if (result == VK_SUCCESS)
      *module = current;
   return result;
}

VkResult
vn_shader_rewrite_stage(VkPipelineShaderStageCreateInfo *stage,
                        struct vn_shader_rewrite_options options,
                       const struct vn_int64_spec_map *module_spec_map,
                       struct vn_int64_stage_rewrite **replacement)
{
   const VkShaderModuleCreateInfo *source = vn_int64_inline_module(stage);
   const VkSpecializationInfo *spec = stage->pSpecializationInfo;
   if (!source && (!module_spec_map || !spec || !spec->mapEntryCount))
      return VK_NOT_READY;

   VkShaderModuleCreateInfo module = {0};
   struct vn_int64_spec_map *inline_spec_map = NULL;
   VkResult result = VK_SUCCESS;
   if (source) {
      options.tess_isoline &= stage->stage == VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT;
      result = vn_shader_rewrite_module(source, options, &module, &inline_spec_map);
      if (result != VK_SUCCESS)
         return result;
   }

   struct vn_int64_stage_rewrite *shader = calloc(1, sizeof(*shader));
   if (!shader) {
      free((void *)module.pCode);
      free(inline_spec_map);
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   }
   shader->module = module;
   VkPipelineShaderStageCreateInfo fixed = *stage;
   if (source && !replace_inline_module(&fixed, source, shader))
      result = VK_ERROR_FEATURE_NOT_PRESENT;
   const struct vn_int64_spec_map *map = source ? inline_spec_map : module_spec_map;
   if (result == VK_SUCCESS && map && spec && spec->mapEntryCount) {
      result = rewrite_specialization(spec, map, &shader->specialization);
      fixed.pSpecializationInfo = shader->specialization;
   }
   free(inline_spec_map);
   if (result != VK_SUCCESS) {
      vn_int64_free_stage_rewrites(shader);
      return result;
   }

   *stage = fixed;
   shader->next = *replacement;
   *replacement = shader;
   return VK_SUCCESS;
}

void
vn_int64_free_stage_rewrites(struct vn_int64_stage_rewrite *shaders)
{
   while (shaders) {
      struct vn_int64_stage_rewrite *next = shaders->next;
      free((void *)shaders->module.pCode);
      free(shaders->specialization);
      free(shaders);
      shaders = next;
   }
}

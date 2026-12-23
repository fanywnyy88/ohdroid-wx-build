/* SPDX-License-Identifier: MIT */
#include "vn_vertex_replay.h"
#include "vn_xfb_position.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "compiler/spirv/spirv.h"

enum {
   HEADER_WORDS = 5,
   DRAW_WORDS = sizeof(struct vn_vertex_replay_draw) / sizeof(uint32_t),
   DRAW_INDEXED = offsetof(struct vn_vertex_replay_draw, indexed) / sizeof(uint32_t),
   DRAW_RESTART = offsetof(struct vn_vertex_replay_draw, restart_indices) / sizeof(uint32_t),
   DRAW_CAPTURE = offsetof(struct vn_vertex_replay_draw, capture_base) / sizeof(uint32_t),
   DRAW_INDEX = offsetof(struct vn_vertex_replay_draw, draw_index) / sizeof(uint32_t),
   DRAW_BASE_INSTANCE = offsetof(struct vn_vertex_replay_draw, base_instance) / sizeof(uint32_t),
   DRAW_SHARED_CAPTURE = offsetof(struct vn_vertex_replay_draw, shared_capture) / sizeof(uint32_t),
   DRAW_INSTANCE_CAPTURE = offsetof(struct vn_vertex_replay_draw, instance_capture_base) / sizeof(uint32_t),
   MAX_ID_BOUND = 1u << 20,
   MAX_IO = 136,
};

enum scalar { UINT, SINT, FLOAT, SCALAR_COUNT };

struct id_info {
   const uint32_t *def;
   const uint32_t *builtin, *location, *component;
   const uint32_t *descriptor_set, *binding;
   bool invariant, flat, noperspective, relaxed;
};

struct interface {
   uint32_t id, type, scalar_type, width;
   enum scalar scalar;
   struct id_info info;
   bool output, position_member, per_instance;
};

struct vertex_module {
   const uint32_t *words, *entry;
   size_t count, annotation_offset, function_offset, name_words;
   uint32_t bound, base_types[SCALAR_COUNT][5], bool_type, void_type, function_type;
   uint32_t io_count, words_per_vertex, input_words_per_vertex, position_word;
   uint32_t descriptor_sets;
   uint32_t position_block, position_type, position_member;
   SpvScope atomic_scope;
   bool separate_inputs;
   struct interface io[MAX_IO];
   struct id_info *ids;
};

struct builder {
   uint32_t *words;
   size_t count, capacity;
   uint32_t next_id;
   bool failed;
};

static unsigned
opcode(const uint32_t *inst)
{
   return inst[0] & 0xffff;
}

static size_t
length(const uint32_t *inst)
{
   return inst[0] >> 16;
}

static void
append(struct builder *b, size_t count, const uint32_t *words)
{
   if (count > b->capacity - b->count) {
      b->failed = true;
      return;
   }
   memcpy(b->words + b->count, words, count * sizeof(*words));
   b->count += count;
}

VkResult
vn_vertex_replay_writes_storage(const VkShaderModuleCreateInfo *source, bool *writes)
{
   *writes = false;
   const size_t count = source->codeSize / sizeof(uint32_t);
   const uint32_t *words = source->pCode;
   if (source->codeSize % sizeof(uint32_t) || !words || count < HEADER_WORDS ||
       words[0] != SpvMagicNumber || !words[3] || words[3] > MAX_ID_BOUND)
      return VK_ERROR_FEATURE_NOT_PRESENT;
   bool has_storage_pointer = false;
   for (size_t i = HEADER_WORDS; i < count;) {
      const uint32_t *inst = words + i;
      const size_t len = length(inst);
      const unsigned op = opcode(inst);
      if (!len || len > count - i)
         return VK_ERROR_FEATURE_NOT_PRESENT;
      if (op == SpvOpImageWrite || (op >= SpvOpAtomicLoad && op <= SpvOpAtomicXor) ||
          op == SpvOpAtomicFlagTestAndSet || op == SpvOpAtomicFlagClear ||
          op == SpvOpAtomicFAddEXT || op == SpvOpAtomicFMinEXT || op == SpvOpAtomicFMaxEXT) {
         *writes = true;
         return VK_SUCCESS;
      }
      if (op == SpvOpTypePointer && len == 4 &&
          (inst[2] == SpvStorageClassStorageBuffer || inst[2] == SpvStorageClassPhysicalStorageBuffer ||
           inst[2] == SpvStorageClassUniform))
         has_storage_pointer = true;
      i += len;
   }
   if (!has_storage_pointer)
      return VK_SUCCESS;

   /* Pointer types precede the declarations and instructions which use them.
    * Mark typed memory destinations and check write instructions separately. */
   const uint32_t bound = words[3];
   uint8_t *storage = calloc(bound, 1);
   if (!storage)
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   for (size_t i = HEADER_WORDS; i < count; i += length(words + i)) {
      const uint32_t *inst = words + i;
      const size_t len = length(inst);
      switch (opcode(inst)) {
      case SpvOpTypePointer:
         if (len == 4 && inst[1] < bound)
            storage[inst[1]] = inst[2] == SpvStorageClassStorageBuffer ||
                               inst[2] == SpvStorageClassPhysicalStorageBuffer ||
                               inst[2] == SpvStorageClassUniform;
         break;
      case SpvOpVariable:
      case SpvOpAccessChain:
      case SpvOpInBoundsAccessChain:
      case SpvOpPtrAccessChain:
      case SpvOpInBoundsPtrAccessChain:
      case SpvOpFunctionParameter:
      case SpvOpFunctionCall:
      case SpvOpCopyObject:
      case SpvOpBitcast:
      case SpvOpConvertUToPtr:
      case SpvOpLoad:
      case SpvOpPhi:
      case SpvOpSelect:
         if (len >= 3 && inst[1] < bound && inst[2] < bound)
            storage[inst[2]] = storage[inst[1]];
         break;
      default:
         break;
      }
   }
   for (size_t i = HEADER_WORDS; i < count; i += length(words + i)) {
      const uint32_t *inst = words + i;
      const unsigned op = opcode(inst);
      if ((op == SpvOpStore || op == SpvOpCopyMemory || op == SpvOpCopyMemorySized) &&
          length(inst) >= 3 && inst[1] < bound && storage[inst[1]]) {
         *writes = true;
         break;
      }
   }
   free(storage);
   return VK_SUCCESS;
}

static void
emit(struct builder *b, SpvOp op, size_t count, const uint32_t *operands)
{
   const uint32_t inst = ((count + 1) << 16) | op;
   append(b, 1, &inst);
   if (count)
      append(b, count, operands);
}

#define EMIT(b, op, ...)                                                        \
   emit((b), (op), sizeof((uint32_t[]){ __VA_ARGS__ }) / sizeof(uint32_t),        \
        (uint32_t[]){ __VA_ARGS__ })

static uint32_t
new_id(struct builder *b)
{
   return b->next_id++;
}

static bool
index_instruction(struct vertex_module *m, size_t offset, const char *name)
{
   const uint32_t *inst = m->words + offset;
   const size_t len = length(inst);
   const unsigned op = opcode(inst);
   if (op == SpvOpEntryPoint) {
      if (m->entry || len < 4 || len > UINT16_MAX - 2 || inst[1] != SpvExecutionModelVertex ||
          !inst[2] || inst[2] >= m->bound)
         return false;
      const size_t bytes = strlen(name) + 1;
      m->name_words = (bytes + 3) / 4;
      if (m->name_words > len - 3 || memcmp(inst + 3, name, bytes))
         return false;
      m->entry = inst;
   } else if (op == SpvOpMemoryModel && len == 3 && inst[2] == SpvMemoryModelVulkan) {
      m->atomic_scope = SpvScopeQueueFamily;
   } else if (op == SpvOpExecutionMode || op == SpvOpExecutionModeId) {
      if (op != SpvOpExecutionMode || len != 4 || !m->entry || inst[1] != m->entry[2] ||
          inst[2] < SpvExecutionModeDenormPreserve || inst[2] > SpvExecutionModeRoundingModeRTZ)
         return false;
   } else if (op == SpvOpGroupDecorate || op == SpvOpGroupMemberDecorate || op == SpvOpDecorateId) {
      return false;
   } else if (op == SpvOpDecorate) {
      if (len < 3 || inst[1] >= m->bound)
         return false;
      struct id_info *info = &m->ids[inst[1]];
      switch (inst[2]) {
      case SpvDecorationBuiltIn:
         if (len != 4) return false;
         info->builtin = inst;
         break;
      case SpvDecorationLocation:
         if (len != 4) return false;
         info->location = inst;
         break;
      case SpvDecorationComponent:
         if (len != 4) return false;
         info->component = inst;
         break;
      case SpvDecorationDescriptorSet:
         if (len != 4) return false;
         info->descriptor_set = inst;
         break;
      case SpvDecorationBinding:
         if (len != 4) return false;
         info->binding = inst;
         break;
      case SpvDecorationInvariant: info->invariant = true; break;
      case SpvDecorationFlat: info->flat = true; break;
      case SpvDecorationNoPerspective: info->noperspective = true; break;
      case SpvDecorationRelaxedPrecision: info->relaxed = true; break;
      default: break;
      }
   } else if (op >= SpvOpTypeVoid && op < SpvOpTypeForwardPointer) {
      if (len < 2 || inst[1] >= m->bound || (op == SpvOpTypePointer && len != 4))
         return false;
      if (!m->annotation_offset)
         m->annotation_offset = offset;
      m->ids[inst[1]].def = inst;
      if (op == SpvOpTypeInt && len == 4 && inst[2] == 32 && inst[3] <= 1)
         m->base_types[inst[3] ? SINT : UINT][1] = inst[1];
      else if (op == SpvOpTypeFloat && len == 3 && inst[2] == 32)
         m->base_types[FLOAT][1] = inst[1];
      else if (op == SpvOpTypeBool && len == 2)
         m->bool_type = inst[1];
      else if (op == SpvOpTypeVoid && len == 2)
         m->void_type = inst[1];
      else if (op == SpvOpTypeFunction && len == 3 && inst[2] == m->void_type)
         m->function_type = inst[1];
      else if (op == SpvOpTypeVector && len == 4 && inst[3] >= 2 && inst[3] <= 4) {
         for (unsigned kind = 0; kind < SCALAR_COUNT; kind++) {
            if (inst[2] == m->base_types[kind][1])
               m->base_types[kind][inst[3]] = inst[1];
         }
      }
   } else if (op == SpvOpFunction && !m->function_offset) {
      m->function_offset = offset;
   } else if (op == SpvOpVariable) {
      if (len < 4 || inst[2] >= m->bound)
         return false;
      /* The internal compute dispatch has no vertex push constants.
       * Layouts can still declare ranges that this shader does not use.
       */
      if (inst[3] == SpvStorageClassPushConstant)
         return false;
      if (!m->function_offset)
         m->ids[inst[2]].def = inst;
   }
   return true;
}

static bool
vertex_input(uint32_t builtin)
{
   switch (builtin) {
   case SpvBuiltInVertexIndex:
   case SpvBuiltInInstanceIndex:
   case SpvBuiltInBaseVertex:
   case SpvBuiltInBaseInstance:
   case SpvBuiltInDrawIndex:
      return true;
   default:
      return false;
   }
}

static bool
collect_interface(struct vertex_module *m, uint32_t set, uint32_t binding)
{
   for (size_t i = 3 + m->name_words; i < length(m->entry); i++) {
      const uint32_t id = m->entry[i];
      if (!id || id >= m->bound)
         return false;
      const uint32_t *descriptor = m->ids[id].descriptor_set;
      if (descriptor) {
         if (descriptor[3] >= 32)
            return false;
         m->descriptor_sets |= 1u << descriptor[3];
      }
   }
   /* Direct scalar and vector inputs are captured in their shader representation. */
   for (uint32_t id = 1; id < m->bound; id++) {
      const struct id_info *info = &m->ids[id];
      const uint32_t *var = info->def;
      if (info->descriptor_set && info->binding && info->descriptor_set[3] == set && info->binding[3] == binding)
         return false;
      if (!var || opcode(var) != SpvOpVariable ||
          (var[3] != SpvStorageClassInput && var[3] != SpvStorageClassOutput))
         continue;
      const bool output = var[3] == SpvStorageClassOutput;
      if (m->io_count == MAX_IO || var[1] >= m->bound)
         return false;
      const uint32_t *pointer = m->ids[var[1]].def;
      if (!pointer || opcode(pointer) != SpvOpTypePointer || length(pointer) != 4)
         return false;
      struct interface io = { .id = id, .type = pointer[3], .info = *info, .output = output };
      if (id == m->position_block) {
         if (!output || pointer[3] >= m->bound)
            return false;
         const uint32_t *block = m->ids[pointer[3]].def;
         if (!block || opcode(block) != SpvOpTypeStruct || length(block) <= 2 + m->position_member)
            return false;
         m->position_type = pointer[3];
         io.type = block[2 + m->position_member];
         io.position_member = true;
      }
      for (unsigned kind = 0; kind < SCALAR_COUNT && !io.width; kind++) {
         for (unsigned width = 1; width <= 4; width++) {
            if (io.type && io.type == m->base_types[kind][width]) {
               io.scalar = kind;
               io.scalar_type = m->base_types[kind][1];
               io.width = width;
               break;
            }
         }
      }
      if (!io.width)
         return false;
      if (!output) {
         if (info->builtin && (!vertex_input(info->builtin[3]) || io.width != 1 || io.scalar == FLOAT))
            return false;
         if (!info->builtin && !info->location)
            return false;
      } else if (info->builtin) {
         if (info->builtin[3] != SpvBuiltInPosition || io.width != 4 || io.scalar != FLOAT)
            return false;
      } else if (!info->location && !io.position_member) {
         return false;
      }
      if (output && io.width == 4 && io.scalar == FLOAT && (io.position_member || info->builtin))
         m->position_word = m->words_per_vertex;
      m->io[m->io_count++] = io;
      m->words_per_vertex += output ? io.width : 0;
      m->input_words_per_vertex += !output && !info->builtin ? io.width : 0;
   }
   return m->words_per_vertex != 0;
}

struct replay_ids {
   uint32_t entry, first_input, second_input, buffer, buffer_array, buffer_block;
   uint32_t buffer_ptr, uint_ptr, position_pointer;
   uint32_t types[SCALAR_COUNT][5], bool_type, void_type, function_type;
   uint32_t invocation_type, input_ptr, restart_marker, constants[DRAW_WORDS + MAX_IO * 4 + 1];
   uint32_t vertex_outputs[MAX_IO];
};

static uint32_t
constant(struct builder *b, struct replay_ids *r, uint32_t value)
{
   if (!r->constants[value]) {
      r->constants[value] = new_id(b);
      EMIT(b, SpvOpConstant, r->types[UINT][1], r->constants[value], value);
   }
   return r->constants[value];
}

static uint32_t
type_pointer(struct builder *b, SpvStorageClass storage, uint32_t type)
{
   const uint32_t id = new_id(b);
   EMIT(b, SpvOpTypePointer, id, storage, type);
   return id;
}

static void
emit_annotations(struct builder *b, const struct vertex_module *m,
                 const struct replay_ids *r, bool compute, uint32_t set, uint32_t binding)
{
   EMIT(b, SpvOpDecorate, r->buffer_array, SpvDecorationArrayStride, 4);
   EMIT(b, SpvOpDecorate, r->buffer_block, SpvDecorationBlock);
   EMIT(b, SpvOpMemberDecorate, r->buffer_block, 0, SpvDecorationOffset, 0);
   EMIT(b, SpvOpDecorate, r->buffer, SpvDecorationDescriptorSet, set);
   EMIT(b, SpvOpDecorate, r->buffer, SpvDecorationBinding, binding);
   if (compute) {
      EMIT(b, SpvOpDecorate, r->first_input, SpvDecorationBuiltIn, SpvBuiltInGlobalInvocationId);
      return;
   }
   EMIT(b, SpvOpMemberDecorate, r->buffer_block, 0, SpvDecorationNonWritable);
   EMIT(b, SpvOpDecorate, r->first_input, SpvDecorationBuiltIn, SpvBuiltInVertexIndex);
   EMIT(b, SpvOpDecorate, r->second_input, SpvDecorationBuiltIn, SpvBuiltInInstanceIndex);
   for (uint32_t i = 0; i < m->io_count; i++) {
      const struct id_info *info = &m->io[i].info;
      const uint32_t id = r->vertex_outputs[i];
      if (!id)
         continue;
      if (m->io[i].position_member)
         EMIT(b, SpvOpDecorate, id, SpvDecorationBuiltIn, SpvBuiltInPosition);
      if (info->builtin) EMIT(b, SpvOpDecorate, id, SpvDecorationBuiltIn, info->builtin[3]);
      if (info->location) EMIT(b, SpvOpDecorate, id, SpvDecorationLocation, info->location[3]);
      if (info->component) EMIT(b, SpvOpDecorate, id, SpvDecorationComponent, info->component[3]);
      if (info->invariant) EMIT(b, SpvOpDecorate, id, SpvDecorationInvariant);
      if (info->flat) EMIT(b, SpvOpDecorate, id, SpvDecorationFlat);
      if (info->noperspective) EMIT(b, SpvOpDecorate, id, SpvDecorationNoPerspective);
      if (info->relaxed) EMIT(b, SpvOpDecorate, id, SpvDecorationRelaxedPrecision);
   }
}

static uint32_t
scalar_type(struct builder *b, struct replay_ids *r, enum scalar kind)
{
   if (!r->types[kind][1]) {
      r->types[kind][1] = new_id(b);
      if (kind == FLOAT)
         EMIT(b, SpvOpTypeFloat, r->types[kind][1], 32);
      else
         EMIT(b, SpvOpTypeInt, r->types[kind][1], 32, kind == SINT);
   }
   return r->types[kind][1];
}

static uint32_t
value_type(struct builder *b, struct replay_ids *r, enum scalar kind, uint32_t width)
{
   const uint32_t scalar = scalar_type(b, r, kind);
   if (!r->types[kind][width]) {
      r->types[kind][width] = new_id(b);
      EMIT(b, SpvOpTypeVector, r->types[kind][width], scalar, width);
   }
   return r->types[kind][width];
}

static void
emit_replay_globals(struct builder *b, const struct vertex_module *m,
                    struct replay_ids *r, bool compute)
{
   const uint32_t uint = scalar_type(b, r, UINT);
   if (!r->void_type) {
      r->void_type = new_id(b);
      EMIT(b, SpvOpTypeVoid, r->void_type);
   }
   if (!r->function_type) {
      r->function_type = new_id(b);
      EMIT(b, SpvOpTypeFunction, r->function_type, r->void_type);
   }
   if (!r->bool_type) {
      r->bool_type = new_id(b);
      EMIT(b, SpvOpTypeBool, r->bool_type);
   }
   EMIT(b, SpvOpTypeRuntimeArray, r->buffer_array, uint);
   EMIT(b, SpvOpTypeStruct, r->buffer_block, r->buffer_array);
   r->buffer_ptr = type_pointer(b, SpvStorageClassStorageBuffer, r->buffer_block);
   r->uint_ptr = type_pointer(b, SpvStorageClassStorageBuffer, uint);
   EMIT(b, SpvOpVariable, r->buffer_ptr, r->buffer, SpvStorageClassStorageBuffer);

   r->invocation_type = compute ? value_type(b, r, UINT, 3) : uint;
   r->input_ptr = type_pointer(b, SpvStorageClassInput, r->invocation_type);
   EMIT(b, SpvOpVariable, r->input_ptr, r->first_input, SpvStorageClassInput);
   if (compute && m->position_type) {
      r->position_pointer = type_pointer(b, SpvStorageClassPrivate, m->base_types[FLOAT][4]);
      constant(b, r, m->position_member);
   }
   if (!compute) {
      EMIT(b, SpvOpVariable, r->input_ptr, r->second_input, SpvStorageClassInput);
      for (uint32_t i = 0; i < m->io_count; i++) {
         if (!r->vertex_outputs[i])
            continue;
         const struct interface *io = &m->io[i];
         const uint32_t type = value_type(b, r, io->scalar, io->width);
         const uint32_t ptr = type_pointer(b, SpvStorageClassOutput, type);
         EMIT(b, SpvOpVariable, ptr, r->vertex_outputs[i], SpvStorageClassOutput);
      }
   }
   for (uint32_t i = 0; i < DRAW_WORDS; i++)
      constant(b, r, i);
   constant(b, r, m->words_per_vertex);
   for (uint32_t i = 0; i < m->words_per_vertex; i++)
      constant(b, r, DRAW_WORDS + i);
   if (compute) {
      r->restart_marker = new_id(b);
      EMIT(b, SpvOpConstant, uint, r->restart_marker, UINT32_MAX);
      constant(b, r, DRAW_WORDS);
      for (uint32_t i = 1; i <= m->input_words_per_vertex + 1; i++)
         constant(b, r, i);
   }
}

static uint32_t
read_uint(struct builder *b, const struct replay_ids *r, uint32_t index)
{
   const uint32_t pointer = new_id(b), value = new_id(b);
   EMIT(b, SpvOpAccessChain, r->uint_ptr, pointer, r->buffer, r->constants[0], index);
   EMIT(b, SpvOpLoad, r->types[UINT][1], value, pointer);
   return value;
}

static uint32_t
binary(struct builder *b, SpvOp op, uint32_t type, uint32_t a, uint32_t c)
{
   const uint32_t value = new_id(b);
   EMIT(b, op, type, value, a, c);
   return value;
}

static uint32_t
bitcast(struct builder *b, uint32_t to, uint32_t from, uint32_t value)
{
   if (to == from)
      return value;
   const uint32_t result = new_id(b);
   EMIT(b, SpvOpBitcast, to, result, value);
   return result;
}

static void
emit_exports(struct builder *b, const struct vertex_module *m, const struct replay_ids *r,
             uint32_t slot, bool compute)
{
   const uint32_t uint = r->types[UINT][1];
   uint32_t offset = DRAW_WORDS;
   for (uint32_t i = 0; i < m->io_count; i++) {
      const struct interface *io = &m->io[i];
      if (!io->output)
         continue;
      const uint32_t scalar = compute ? io->scalar_type : r->types[io->scalar][1];
      const uint32_t type = compute ? io->type : r->types[io->scalar][io->width];
      uint32_t values[4] = { 0 }, value = 0;
      if (compute) {
         uint32_t address = io->id;
         if (io->position_member) {
            address = new_id(b);
            EMIT(b, SpvOpAccessChain, r->position_pointer, address, io->id,
                 r->constants[m->position_member]);
         }
         value = new_id(b);
         EMIT(b, SpvOpLoad, type, value, address);
      }
      for (uint32_t k = 0; k < io->width; k++) {
         const uint32_t index = binary(b, SpvOpIAdd, uint, slot, r->constants[offset++]);
         if (compute) {
            uint32_t part = value;
            if (io->width > 1) {
               part = new_id(b);
               EMIT(b, SpvOpCompositeExtract, scalar, part, value, k);
            }
            const uint32_t word = bitcast(b, uint, scalar, part), pointer = new_id(b);
            EMIT(b, SpvOpAccessChain, r->uint_ptr, pointer, r->buffer, r->constants[0], index);
            EMIT(b, SpvOpStore, pointer, word);
         } else {
            const uint32_t word = read_uint(b, r, index);
            values[k] = bitcast(b, scalar, uint, word);
         }
      }
      if (!compute) {
         value = values[0];
         if (io->width > 1) {
            value = new_id(b);
            uint32_t operands[6] = { type, value };
            memcpy(operands + 2, values, io->width * sizeof(uint32_t));
            emit(b, SpvOpCompositeConstruct, 2 + io->width, operands);
         }
         EMIT(b, SpvOpStore, r->vertex_outputs[i], value);
      }
   }
}

static uint32_t
select_uint(struct builder *b, const struct replay_ids *r, uint32_t condition, uint32_t yes, uint32_t no)
{
   const uint32_t result = new_id(b);
   EMIT(b, SpvOpSelect, r->types[UINT][1], result, condition, yes, no);
   return result;
}

static uint32_t
vertex_builtin(struct builder *b, const struct replay_ids *r, uint32_t builtin,
               const uint32_t invocation[2], const uint32_t draw[DRAW_WORDS],
               uint32_t indexed, uint32_t input_record)
{
   switch (builtin) {
   case SpvBuiltInVertexIndex: {
      const uint32_t direct = binary(b, SpvOpIAdd, r->types[UINT][1], invocation[0], draw[2]);
      /* Non-indexed draws with no attributes have no capture storage. */
      const uint32_t address = select_uint(b, r, indexed, input_record, r->constants[0]);
      return select_uint(b, r, indexed, read_uint(b, r, address), direct);
   }
   case SpvBuiltInInstanceIndex:
      return binary(b, SpvOpIAdd, r->types[UINT][1], invocation[1], draw[3]);
   case SpvBuiltInBaseVertex:
      return draw[2];
   case SpvBuiltInBaseInstance:
      return draw[DRAW_BASE_INSTANCE];
   default: /* The only other supported built-in is DrawIndex. */
      return draw[DRAW_INDEX];
   }
}

static void
emit_inputs(struct builder *b, const struct vertex_module *m, const struct replay_ids *r,
            uint32_t vertex, const uint32_t invocation[2], const uint32_t draw[DRAW_WORDS], uint32_t indexed)
{
   const uint32_t uint = r->types[UINT][1];
   const uint32_t vertices = binary(b, SpvOpIMul, uint, draw[0], draw[1]);
   const uint32_t output_words =
      binary(b, SpvOpIMul, uint, vertices, r->constants[m->words_per_vertex]);
   const uint32_t packed = binary(b, SpvOpIAdd, uint, output_words, r->constants[DRAW_WORDS]);
   const uint32_t fixed = binary(b, SpvOpINotEqual, r->bool_type, draw[DRAW_CAPTURE], r->constants[0]);
   const uint32_t inputs = select_uint(b, r, fixed, draw[DRAW_CAPTURE], packed);
   const uint32_t shared =
      binary(b, SpvOpINotEqual, r->bool_type, draw[DRAW_SHARED_CAPTURE], r->constants[0]);
   const uint32_t ordinal = select_uint(b, r, shared, invocation[0], vertex);
   const uint32_t vertex_inputs =
      binary(b, SpvOpIMul, uint, ordinal, r->constants[m->input_words_per_vertex + 1]);
   const uint32_t start = binary(b, SpvOpIAdd, uint, inputs, vertex_inputs);
   uint32_t instance_start = start;
   if (m->separate_inputs) {
      const uint32_t base = draw[DRAW_INSTANCE_CAPTURE];
      const uint32_t split = binary(b, SpvOpINotEqual, r->bool_type, base, r->constants[0]);
      const uint32_t record = binary(b, SpvOpIMul, uint, invocation[1], r->constants[m->input_words_per_vertex + 1]);
      const uint32_t separate = binary(b, SpvOpIAdd, uint, base, record);
      instance_start = select_uint(b, r, split, separate, start);
   }
   uint32_t offset = 1;
   for (uint32_t i = 0; i < m->io_count; i++) {
      const struct interface *io = &m->io[i];
      if (io->output)
         continue;
      uint32_t value;
      if (io->info.builtin) {
         const uint32_t word = vertex_builtin(b, r, io->info.builtin[3], invocation, draw, indexed, start);
         value = bitcast(b, io->type, uint, word);
      } else {
         uint32_t operands[6] = { io->type };
         for (uint32_t k = 0; k < io->width; k++) {
            const uint32_t record = io->per_instance ? instance_start : start;
            const uint32_t index = binary(b, SpvOpIAdd, uint, record, r->constants[offset++]);
            const uint32_t word = read_uint(b, r, index);
            operands[2 + k] = bitcast(b, io->scalar_type, uint, word);
         }
         value = operands[2];
         if (io->width > 1) {
            operands[1] = value = new_id(b);
            emit(b, SpvOpCompositeConstruct, 2 + io->width, operands);
         }
      }
      EMIT(b, SpvOpStore, io->id, value);
   }
}

static void
emit_replay_main(struct builder *b, const struct vertex_module *m,
                 const struct replay_ids *r, bool compute, bool count_invocations)
{
   EMIT(b, SpvOpFunction, r->void_type, r->entry, SpvFunctionControlMaskNone, r->function_type);
   EMIT(b, SpvOpLabel, new_id(b));
   uint32_t draw[DRAW_WORDS];
   for (unsigned i = 0; i < DRAW_WORDS; i++)
      draw[i] = read_uint(b, r, r->constants[i]);
   const uint32_t uint = r->types[UINT][1];
   const uint32_t indexed =
      binary(b, SpvOpINotEqual, r->bool_type, draw[DRAW_INDEXED], r->constants[0]);
   uint32_t invocation[2];
   uint32_t end = 0;
   if (compute) {
      const uint32_t global = new_id(b);
      EMIT(b, SpvOpLoad, r->invocation_type, global, r->first_input);
      uint32_t in_range[2];
      for (unsigned i = 0; i < 2; i++) {
         invocation[i] = new_id(b);
         EMIT(b, SpvOpCompositeExtract, uint, invocation[i], global, i);
         in_range[i] = binary(b, SpvOpULessThan, r->bool_type, invocation[i], draw[i]);
      }
      const uint32_t has_restart =
         binary(b, SpvOpINotEqual, r->bool_type, draw[DRAW_RESTART], r->constants[0]);
      const uint32_t index_valid = binary(b, SpvOpLogicalAnd, r->bool_type, has_restart, in_range[0]);
      const uint32_t index = binary(b, SpvOpIAdd, uint, draw[DRAW_RESTART], invocation[0]);
      const uint32_t address = select_uint(b, r, index_valid, index, r->constants[0]);
      const uint32_t value = read_uint(b, r, address);
      const uint32_t marker = binary(b, SpvOpIEqual, r->bool_type, value, r->restart_marker);
      const uint32_t skip = binary(b, SpvOpLogicalAnd, r->bool_type, has_restart, marker);
      const uint32_t live = new_id(b);
      EMIT(b, SpvOpLogicalNot, r->bool_type, live, skip);
      const uint32_t in_bounds = binary(b, SpvOpLogicalAnd, r->bool_type, in_range[0], in_range[1]);
      const uint32_t valid = binary(b, SpvOpLogicalAnd, r->bool_type, in_bounds, live);
      const uint32_t body = new_id(b);
      end = new_id(b);
      EMIT(b, SpvOpSelectionMerge, end, SpvSelectionControlMaskNone);
      EMIT(b, SpvOpBranchConditional, valid, body, end);
      EMIT(b, SpvOpLabel, body);
   } else {
      const uint32_t vertex = new_id(b), instance = new_id(b);
      EMIT(b, SpvOpLoad, uint, vertex, r->first_input);
      EMIT(b, SpvOpLoad, uint, instance, r->second_input);
      const uint32_t base = select_uint(b, r, indexed, r->constants[0], draw[2]);
      invocation[0] = binary(b, SpvOpISub, uint, vertex, base);
      invocation[1] = binary(b, SpvOpISub, uint, instance, draw[3]);
   }
   const uint32_t row = binary(b, SpvOpIMul, uint, invocation[1], draw[0]);
   const uint32_t vertex = binary(b, SpvOpIAdd, uint, invocation[0], row);
   if (compute) {
      emit_inputs(b, m, r, vertex, invocation, draw, indexed);
      EMIT(b, SpvOpFunctionCall, r->void_type, new_id(b), m->entry[2]);
      if (count_invocations) {
         /* The counted replay caller reserves the last bound word. */
         const uint32_t words = new_id(b), pointer = new_id(b);
         EMIT(b, SpvOpArrayLength, uint, words, r->buffer, 0);
         const uint32_t index = binary(b, SpvOpISub, uint, words, r->constants[1]);
         EMIT(b, SpvOpAccessChain, r->uint_ptr, pointer, r->buffer, r->constants[0], index);
         EMIT(b, SpvOpAtomicIAdd, uint, new_id(b), pointer, r->constants[m->atomic_scope],
              r->constants[SpvMemorySemanticsMaskNone], r->constants[1]);
      }
   }
   const uint32_t slot = binary(b, SpvOpIMul, uint, vertex, r->constants[m->words_per_vertex]);
   emit_exports(b, m, r, slot, compute);
   if (compute) {
      EMIT(b, SpvOpBranch, end);
      EMIT(b, SpvOpLabel, end);
   }
   emit(b, SpvOpReturn, 0, NULL);
   emit(b, SpvOpFunctionEnd, 0, NULL);
}

static void
emit_entry(struct builder *b, const struct vertex_module *m, const struct replay_ids *r, bool compute)
{
   const size_t names = m->name_words;
   const size_t interfaces = compute ? length(m->entry) - 3 - names : 0;
   uint32_t len = 3 + names + interfaces + 2;
   if (!compute) {
      len++;
      for (uint32_t i = 0; i < m->io_count; i++)
         len += r->vertex_outputs[i] != 0;
   }
   const uint32_t start[] = { len << 16 | SpvOpEntryPoint,
      compute ? SpvExecutionModelGLCompute : SpvExecutionModelVertex, r->entry };
   append(b, 3, start);
   append(b, names + interfaces, m->entry + 3);
   append(b, 1, &r->buffer);
   append(b, 1, &r->first_input);
   if (compute) {
      EMIT(b, SpvOpExecutionMode, r->entry, SpvExecutionModeLocalSize, VN_VERTEX_REPLAY_LOCAL_SIZE, 1, 1);
   } else {
      append(b, 1, &r->second_input);
      for (uint32_t i = 0; i < m->io_count; i++) {
         if (r->vertex_outputs[i])
            append(b, 1, &r->vertex_outputs[i]);
      }
   }
}

static bool
stage_decoration(unsigned value)
{
   return value == SpvDecorationBuiltIn || value == SpvDecorationLocation ||
          value == SpvDecorationComponent || value == SpvDecorationInvariant ||
          value == SpvDecorationFlat || value == SpvDecorationNoPerspective;
}

static bool
interface_storage(uint32_t storage)
{
   return storage == SpvStorageClassInput || storage == SpvStorageClassOutput;
}

static void
emit_compute_source(struct builder *b, const struct vertex_module *m,
                    struct replay_ids *r, uint32_t set, uint32_t binding)
{
   for (size_t i = HEADER_WORDS; i < m->count; i += length(m->words + i)) {
      const uint32_t *inst = m->words + i;
      const size_t len = length(inst);
      if (i == m->annotation_offset)
         emit_annotations(b, m, r, true, set, binding);
      if (i == m->function_offset)
         emit_replay_globals(b, m, r, true);
      switch (opcode(inst)) {
      case SpvOpEntryPoint:
         emit_entry(b, m, r, true);
         break;
      case SpvOpExecutionMode:
         EMIT(b, SpvOpExecutionMode, r->entry, inst[2], inst[3]);
         break;
      case SpvOpDecorate: {
         if (inst[1] == m->position_type && inst[2] == SpvDecorationBlock)
            break;
         const uint32_t *var = m->ids[inst[1]].def;
         if (!stage_decoration(inst[2]) || !var || opcode(var) != SpvOpVariable ||
             !interface_storage(var[3]))
            append(b, len, inst);
         break;
      }
      case SpvOpMemberDecorate:
         if (len >= 4 && inst[1] == m->position_type && stage_decoration(inst[3]))
            break;
         append(b, len, inst);
         break;
      case SpvOpTypePointer:
      case SpvOpVariable: {
         const size_t storage_word = opcode(inst) == SpvOpVariable ? 3 : 2;
         if (interface_storage(inst[storage_word])) {
            const uint32_t storage = SpvStorageClassPrivate;
            append(b, storage_word, inst);
            append(b, 1, &storage);
            append(b, len - storage_word - 1, inst + storage_word + 1);
         } else {
            append(b, len, inst);
         }
         break;
      }
      default:
         append(b, len, inst);
         break;
      }
   }
}

static VkResult
finish_module(struct builder *b, VkShaderModuleCreateInfo *output)
{
   if (b->failed) {
      free(b->words);
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   }
   b->words[2] = 0;
   b->words[3] = b->next_id;
   *output = (VkShaderModuleCreateInfo) { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
      .pCode = b->words, .codeSize = b->count * sizeof(uint32_t) };
   return VK_SUCCESS;
}

static VkResult
generate(const struct vertex_module *m, bool compute, uint32_t set, uint32_t binding,
         bool count_invocations, VkShaderModuleCreateInfo *output)
{
   struct builder b = { .next_id = compute ? m->bound : 1,
      .capacity = 512 + m->name_words + 40 * m->words_per_vertex +
                  40 * m->input_words_per_vertex + 24 * m->io_count };
   if (compute && __builtin_add_overflow(b.capacity, m->count, &b.capacity))
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   if (b.capacity > SIZE_MAX / sizeof(uint32_t))
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   b.words = malloc(b.capacity * sizeof(uint32_t));
   if (!b.words)
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   append(&b, HEADER_WORDS, m->words);
   struct replay_ids r = { .entry = new_id(&b), .first_input = new_id(&b), .second_input = new_id(&b),
      .buffer = new_id(&b), .buffer_array = new_id(&b), .buffer_block = new_id(&b) };
   if (compute) {
      memcpy(r.types, m->base_types, sizeof(r.types));
      r.void_type = m->void_type;
      r.bool_type = m->bool_type;
      r.function_type = m->function_type;
      emit_compute_source(&b, m, &r, set, binding);
   } else {
      for (uint32_t i = 0; i < m->io_count; i++) {
         if (m->io[i].output)
            r.vertex_outputs[i] = new_id(&b);
      }
      EMIT(&b, SpvOpCapability, SpvCapabilityShader);
      EMIT(&b, SpvOpMemoryModel, SpvAddressingModelLogical, SpvMemoryModelGLSL450);
      emit_entry(&b, m, &r, false);
      emit_annotations(&b, m, &r, false, set, binding);
      emit_replay_globals(&b, m, &r, false);
   }
   emit_replay_main(&b, m, &r, compute, count_invocations);
   return finish_module(&b, output);
}

enum capture_stream { CAPTURE_ALL, CAPTURE_VERTEX, CAPTURE_INSTANCE };

static VkResult
generate_capture(const struct vertex_module *m, enum capture_stream stream,
                 VkShaderModuleCreateInfo *shader, uint32_t *components,
                 struct vn_vertex_capture_layout *layout)
{
   bool occupied[MAX_IO + 1] = { 0 };
   uint32_t offsets[MAX_IO] = { 0 };
   uint32_t end_component = 0, word = 1;
   for (uint32_t i = 0; i < m->io_count; i++) {
      const struct interface *io = &m->io[i];
      if (io->output || io->info.builtin)
         continue;
      const uint32_t offset = word;
      word += io->width;
      if (stream != CAPTURE_ALL && io->per_instance != (stream == CAPTURE_INSTANCE))
         continue;
      offsets[i] = offset;
      if (layout) {
         if (layout->count == VN_VERTEX_CAPTURE_MAX_ATTRIBUTES)
            return VK_ERROR_FEATURE_NOT_PRESENT;
         layout->inputs[layout->count++] = (struct vn_vertex_capture_input){ io->id, offset, io->width };
      }
      const uint32_t location = io->info.location[3];
      const uint32_t component = io->info.component ? io->info.component[3] : 0;
      if (location >= MAX_IO || component >= 4 || io->width > 4 - component)
         return VK_ERROR_FEATURE_NOT_PRESENT;
      occupied[location] = true;
      const uint32_t end = 4 * location + component + io->width;
      if (end > end_component)
         end_component = end;
   }
   uint32_t index_location = 0;
   while (occupied[index_location])
      index_location++;
   if (4 * index_location + 1 > end_component)
      end_component = 4 * index_location + 1;
   const uint32_t stride = sizeof(uint32_t) * word;
   if (layout)
      layout->words_per_record = word;

   struct builder b = { .next_id = 1, .capacity = 256 + m->name_words + 64 * m->io_count };
   b.words = malloc(b.capacity * sizeof(uint32_t));
   if (!b.words)
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   append(&b, HEADER_WORDS, m->words);
   EMIT(&b, SpvOpCapability, SpvCapabilityShader);
   EMIT(&b, SpvOpCapability, SpvCapabilityTransformFeedback);
   EMIT(&b, SpvOpMemoryModel, SpvAddressingModelLogical, SpvMemoryModelGLSL450);

   const uint32_t entry = new_id(&b), position = new_id(&b), point_size = new_id(&b);
   const uint32_t vertex_index = new_id(&b), captured_index = new_id(&b);
   uint32_t inputs[MAX_IO] = { 0 }, outputs[MAX_IO] = { 0 }, attributes = 0;
   for (uint32_t i = 0; i < m->io_count; i++) {
      if (!offsets[i])
         continue;
      inputs[i] = new_id(&b);
      outputs[i] = new_id(&b);
      attributes++;
   }
   const uint32_t size = 7 + m->name_words + 2 * attributes;
   const uint32_t start[] = { size << 16 | SpvOpEntryPoint, SpvExecutionModelVertex, entry };
   append(&b, 3, start);
   append(&b, m->name_words, m->entry + 3);
   append(&b, 1, &position);
   append(&b, 1, &point_size);
   append(&b, 1, &vertex_index);
   append(&b, 1, &captured_index);
   for (uint32_t i = 0; i < m->io_count; i++) {
      if (inputs[i]) {
         append(&b, 1, &inputs[i]);
         append(&b, 1, &outputs[i]);
      }
   }
   EMIT(&b, SpvOpExecutionMode, entry, SpvExecutionModeXfb);
   EMIT(&b, SpvOpDecorate, position, SpvDecorationBuiltIn, SpvBuiltInPosition);
   EMIT(&b, SpvOpDecorate, point_size, SpvDecorationBuiltIn, SpvBuiltInPointSize);
   EMIT(&b, SpvOpDecorate, vertex_index, SpvDecorationBuiltIn, SpvBuiltInVertexIndex);
   EMIT(&b, SpvOpDecorate, captured_index, SpvDecorationLocation, index_location);
   EMIT(&b, SpvOpDecorate, captured_index, SpvDecorationXfbBuffer, 0);
   EMIT(&b, SpvOpDecorate, captured_index, SpvDecorationXfbStride, stride);
   EMIT(&b, SpvOpDecorate, captured_index, SpvDecorationOffset, 0);
   for (uint32_t i = 0; i < m->io_count; i++) {
      if (!inputs[i])
         continue;
      const struct interface *io = &m->io[i];
      EMIT(&b, SpvOpDecorate, inputs[i], SpvDecorationLocation, io->info.location[3]);
      EMIT(&b, SpvOpDecorate, outputs[i], SpvDecorationLocation, io->info.location[3]);
      if (io->info.component) {
         EMIT(&b, SpvOpDecorate, inputs[i], SpvDecorationComponent, io->info.component[3]);
         EMIT(&b, SpvOpDecorate, outputs[i], SpvDecorationComponent, io->info.component[3]);
      }
      EMIT(&b, SpvOpDecorate, outputs[i], SpvDecorationXfbBuffer, 0);
      EMIT(&b, SpvOpDecorate, outputs[i], SpvDecorationXfbStride, stride);
      EMIT(&b, SpvOpDecorate, outputs[i], SpvDecorationOffset, 4 * offsets[i]);
   }

   struct replay_ids r = { 0 };
   const uint32_t void_type = new_id(&b), func_type = new_id(&b);
   EMIT(&b, SpvOpTypeVoid, void_type);
   EMIT(&b, SpvOpTypeFunction, func_type, void_type);
   const uint32_t float_type = scalar_type(&b, &r, FLOAT);
   const uint32_t vec4 = value_type(&b, &r, FLOAT, 4);
   const uint32_t uint = scalar_type(&b, &r, UINT);
   uint32_t in_ptr[SCALAR_COUNT][5] = { 0 }, out_ptr[SCALAR_COUNT][5] = { 0 };
   out_ptr[FLOAT][1] = type_pointer(&b, SpvStorageClassOutput, float_type);
   out_ptr[FLOAT][4] = type_pointer(&b, SpvStorageClassOutput, vec4);
   in_ptr[UINT][1] = type_pointer(&b, SpvStorageClassInput, uint);
   out_ptr[UINT][1] = type_pointer(&b, SpvStorageClassOutput, uint);
   EMIT(&b, SpvOpVariable, out_ptr[FLOAT][4], position, SpvStorageClassOutput);
   EMIT(&b, SpvOpVariable, out_ptr[FLOAT][1], point_size, SpvStorageClassOutput);
   EMIT(&b, SpvOpVariable, in_ptr[UINT][1], vertex_index, SpvStorageClassInput);
   EMIT(&b, SpvOpVariable, out_ptr[UINT][1], captured_index, SpvStorageClassOutput);
   const uint32_t zero = new_id(&b), one = new_id(&b), origin = new_id(&b);
   EMIT(&b, SpvOpConstant, float_type, zero, 0);
   EMIT(&b, SpvOpConstant, float_type, one, 0x3f800000);
   EMIT(&b, SpvOpConstantComposite, vec4, origin, zero, zero, zero, one);
   for (uint32_t i = 0; i < m->io_count; i++) {
      if (!inputs[i])
         continue;
      const struct interface *io = &m->io[i];
      const uint32_t type = value_type(&b, &r, io->scalar, io->width);
      uint32_t *in = &in_ptr[io->scalar][io->width], *out = &out_ptr[io->scalar][io->width];
      if (!*in)
         *in = type_pointer(&b, SpvStorageClassInput, type);
      if (!*out)
         *out = type_pointer(&b, SpvStorageClassOutput, type);
      EMIT(&b, SpvOpVariable, *in, inputs[i], SpvStorageClassInput);
      EMIT(&b, SpvOpVariable, *out, outputs[i], SpvStorageClassOutput);
   }
   EMIT(&b, SpvOpFunction, void_type, entry, SpvFunctionControlMaskNone, func_type);
   EMIT(&b, SpvOpLabel, new_id(&b));
   EMIT(&b, SpvOpStore, position, origin);
   EMIT(&b, SpvOpStore, point_size, one);
   const uint32_t index = new_id(&b);
   EMIT(&b, SpvOpLoad, uint, index, vertex_index);
   EMIT(&b, SpvOpStore, captured_index, index);
   for (uint32_t i = 0; i < m->io_count; i++) {
      if (!inputs[i])
         continue;
      const struct interface *io = &m->io[i];
      const uint32_t value = new_id(&b);
      EMIT(&b, SpvOpLoad, r.types[io->scalar][io->width], value, inputs[i]);
      EMIT(&b, SpvOpStore, outputs[i], value);
   }
   emit(&b, SpvOpReturn, 0, NULL);
   emit(&b, SpvOpFunctionEnd, 0, NULL);
   if (components && end_component > *components)
      *components = end_component;
   return finish_module(&b, shader);
}

static VkResult
parse_vertex(const VkShaderModuleCreateInfo *source, const char *entry_name,
             uint32_t descriptor_set, uint32_t binding, struct vertex_module *m)
{
   *m = (struct vertex_module){ .words = source->pCode, .count = source->codeSize / sizeof(uint32_t),
      .atomic_scope = SpvScopeDevice, .position_word = UINT32_MAX };
   if (source->codeSize % sizeof(uint32_t) || m->count < HEADER_WORDS || !m->words || m->words[0] != SpvMagicNumber ||
       m->words[1] < 0x00010400 || m->words[1] > SpvVersion || !m->words[3] || m->words[3] > MAX_ID_BOUND)
      return VK_ERROR_FEATURE_NOT_PRESENT;
   m->bound = m->words[3];
   m->ids = calloc(m->bound, sizeof(*m->ids));
   if (!m->ids)
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   for (size_t i = HEADER_WORDS; i < m->count;) {
      const size_t len = length(m->words + i);
      if (!len || len > m->count - i || !index_instruction(m, i, entry_name))
         return VK_ERROR_FEATURE_NOT_PRESENT;
      i += len;
   }
   if (vn_xfb_vertex_position_member(source, entry_name, &m->position_block, &m->position_member) &&
       m->position_member >= MAX_IO)
      return VK_ERROR_FEATURE_NOT_PRESENT;
   return m->entry && m->annotation_offset && m->function_offset &&
      collect_interface(m, descriptor_set, binding) ? VK_SUCCESS : VK_ERROR_FEATURE_NOT_PRESENT;
}

VkResult
vn_vertex_replay_capture_inputs(const VkShaderModuleCreateInfo *source, const char *entry_name,
                                 struct vn_vertex_capture_layout *layout,
                                 struct vn_vertex_replay_shaders *shaders)
{
   *layout = (struct vn_vertex_capture_layout){ 0 };
   *shaders = (struct vn_vertex_replay_shaders){ 0 };
   struct vertex_module m;
   /* The capture has no descriptors and cannot collide with app bindings. */
   VkResult result = parse_vertex(source, entry_name, UINT32_MAX, UINT32_MAX, &m);
   if (result == VK_SUCCESS) {
      result = generate_capture(&m, CAPTURE_ALL, &shaders->capture, &shaders->capture_output_components, layout);
      shaders->input_words_per_vertex = m.input_words_per_vertex;
   }
   free(m.ids);
   return result;
}

static const VkVertexInputBindingDescription *
instance_input_binding(const VkPipelineVertexInputStateCreateInfo *inputs, uint32_t location)
{
   for (uint32_t a = 0; a < inputs->vertexAttributeDescriptionCount; ++a) {
      if (inputs->pVertexAttributeDescriptions[a].location != location)
         continue;
      const uint32_t binding = inputs->pVertexAttributeDescriptions[a].binding;
      for (uint32_t b = 0; b < inputs->vertexBindingDescriptionCount; ++b) {
         if (inputs->pVertexBindingDescriptions[b].binding == binding)
            return &inputs->pVertexBindingDescriptions[b];
      }
      return NULL;
   }
   return NULL;
}

static bool
separate_instance_inputs(struct vertex_module *m, const VkPipelineVertexInputStateCreateInfo *inputs)
{
   bool any = false;
   for (uint32_t i = 0; i < m->io_count; ++i) {
      struct interface *io = &m->io[i];
      if (io->output || io->info.builtin)
         continue;
      const VkVertexInputBindingDescription *binding = instance_input_binding(inputs, io->info.location[3]);
      if (!binding)
         return false;
      io->per_instance = binding->inputRate == VK_VERTEX_INPUT_RATE_INSTANCE;
      any |= io->per_instance;
   }
   return any;
}

VkResult
vn_vertex_replay_lower_with_inputs(const VkShaderModuleCreateInfo *source, const char *entry_name,
                                   uint32_t descriptor_set, uint32_t binding, bool count_invocations,
                                   const VkPipelineVertexInputStateCreateInfo *inputs,
                                   struct vn_vertex_replay_shaders *shaders)
{
   *shaders = (struct vn_vertex_replay_shaders) { 0 };
   struct vertex_module m;
   VkResult result = parse_vertex(source, entry_name, descriptor_set, binding, &m);
   if (result != VK_SUCCESS)
      goto out;
   m.separate_inputs = inputs && separate_instance_inputs(&m, inputs);
   result = generate(&m, true, descriptor_set, binding, count_invocations, &shaders->compute);
   if (result != VK_SUCCESS)
      goto out;
   result = generate(&m, false, descriptor_set, binding, false, &shaders->vertex);
   if (result == VK_SUCCESS)
      result = generate_capture(&m, CAPTURE_ALL, &shaders->capture, &shaders->capture_output_components, NULL);
   if (result == VK_SUCCESS && m.separate_inputs)
      result = generate_capture(&m, CAPTURE_VERTEX, &shaders->vertex_capture, &shaders->capture_output_components, NULL);
   if (result == VK_SUCCESS && m.separate_inputs)
      result = generate_capture(&m, CAPTURE_INSTANCE, &shaders->instance_capture, &shaders->capture_output_components, NULL);
   if (result != VK_SUCCESS) {
      free((void *)shaders->compute.pCode);
      free((void *)shaders->vertex.pCode);
      free((void *)shaders->capture.pCode);
      free((void *)shaders->vertex_capture.pCode);
      free((void *)shaders->instance_capture.pCode);
      *shaders = (struct vn_vertex_replay_shaders) { 0 };
      goto out;
   }
   shaders->words_per_vertex = m.words_per_vertex;
   shaders->input_words_per_vertex = m.input_words_per_vertex;
   shaders->position_word = m.position_word;
   shaders->descriptor_sets = m.descriptor_sets;
   shaders->position_block = m.position_block != 0;
out:
   free(m.ids);
   return result;
}

VkResult
vn_vertex_replay_lower(const VkShaderModuleCreateInfo *source, const char *entry_name,
                       uint32_t descriptor_set, uint32_t binding, bool count_invocations,
                       struct vn_vertex_replay_shaders *shaders)
{
   return vn_vertex_replay_lower_with_inputs(source, entry_name, descriptor_set, binding, count_invocations,
                                            NULL, shaders);
}

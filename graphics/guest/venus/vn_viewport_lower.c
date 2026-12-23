/* SPDX-License-Identifier: MIT */
#include "vn_viewport.h"

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "compiler/spirv/spirv.h"

enum { HEADER_WORDS = 5, CLIP_PLANES = 6, MAX_SPIRV_BOUND = 0x3fffff };

struct viewport_shader {
   const uint32_t *code, *end;
   const uint32_t *entry, *types, *functions;
   const uint32_t *index_decoration, *index;
   const uint32_t *position;
   uint32_t position_member, position_type, float_type, uint_type, bool_type, index_type;
   bool geometry, triangle_output, has_layer, combined_index_capability;
   bool clip_capability, cull_capability, clip_builtin, cull_builtin;
};

static uint32_t
words(const uint32_t *op)
{
   return *op >> SpvWordCountShift;
}

static SpvOp
opcode(const uint32_t *op)
{
   return *op & SpvOpCodeMask;
}

static const uint32_t *
declaration(const struct viewport_shader *shader, SpvOp kind, uint32_t operand, uint32_t id)
{
   for (const uint32_t *op = shader->types; op < shader->functions; op += words(op)) {
      if (opcode(op) == kind && words(op) > operand && op[operand] == id)
         return op;
   }
   return NULL;
}

static uint32_t
pointer_type(const struct viewport_shader *shader, SpvStorageClass storage, uint32_t type)
{
   for (const uint32_t *op = shader->types; op < shader->functions; op += words(op)) {
      if (opcode(op) == SpvOpTypePointer && words(op) == 4 && op[2] == storage && op[3] == type)
         return op[1];
   }
   return 0;
}

static void
record_builtin(struct viewport_shader *shader, uint32_t builtin)
{
   shader->clip_builtin |= builtin == SpvBuiltInClipDistance;
   shader->cull_builtin |= builtin == SpvBuiltInCullDistance;
   shader->has_layer |= builtin == SpvBuiltInLayer;
}

static bool
parse_module(const VkShaderModuleCreateInfo *source, struct viewport_shader *shader)
{
   shader->code = source->pCode;
   if (!source->pCode || source->codeSize % sizeof(uint32_t) ||
       source->codeSize < HEADER_WORDS * sizeof(uint32_t) || source->pCode[0] != SpvMagicNumber ||
       source->pCode[3] > MAX_SPIRV_BOUND || !source->pCode[3])
      return false;

   shader->end = shader->code + source->codeSize / sizeof(uint32_t);
   for (const uint32_t *op = shader->code + HEADER_WORDS; op < shader->end; op += words(op)) {
      const uint32_t n = words(op);
      if (!n || n > shader->end - op)
         return false;
      const SpvOp kind = opcode(op);
      if (kind >= SpvOpTypeVoid && kind <= SpvOpTypeForwardPointer && !shader->types)
         shader->types = op;
      switch (kind) {
      case SpvOpCapability:
         if (n == 2) {
            if (op[1] == SpvCapabilityTransformFeedback || op[1] == SpvCapabilityGeometryStreams ||
                op[1] == SpvCapabilityShaderViewportMaskNV)
               return false;
            shader->combined_index_capability |= op[1] == SpvCapabilityShaderViewportIndexLayerEXT;
            shader->clip_capability |= op[1] == SpvCapabilityClipDistance;
            shader->cull_capability |= op[1] == SpvCapabilityCullDistance;
         }
         break;
      case SpvOpEntryPoint:
         if (n < 4 || n > UINT16_MAX - 2 || shader->entry)
            return false;
         shader->entry = op;
         shader->geometry = op[1] == SpvExecutionModelGeometry;
         if (!shader->geometry && op[1] != SpvExecutionModelVertex &&
             op[1] != SpvExecutionModelTessellationEvaluation)
            return false;
         break;
      case SpvOpExecutionMode:
         if (n == 3 && shader->entry && op[1] == shader->entry[2])
            shader->triangle_output |= op[2] == SpvExecutionModeOutputTriangleStrip;
         break;
      case SpvOpGroupDecorate:
      case SpvOpGroupMemberDecorate:
      case SpvOpEmitStreamVertex:
         return false;
      case SpvOpDecorate:
         if (n == 4 && op[2] == SpvDecorationBuiltIn) {
            if (op[3] == SpvBuiltInViewportIndex) {
               if (shader->index_decoration)
                  return false;
               shader->index_decoration = op;
            }
            record_builtin(shader, op[3]);
         }
         break;
      case SpvOpMemberDecorate:
         if (n == 5 && op[3] == SpvDecorationBuiltIn) {
            if (op[4] == SpvBuiltInViewportIndex)
               return false;
            record_builtin(shader, op[4]);
         }
         break;
      case SpvOpTypeInt:
         if (n == 4 && op[2] == 32 && !op[3])
            shader->uint_type = op[1];
         break;
      case SpvOpTypeBool:
         if (n == 2)
            shader->bool_type = op[1];
         break;
      case SpvOpFunction:
         if (!shader->functions)
            shader->functions = op;
         break;
      default:
         break;
      }
   }
   /* DXVK can declare both capabilities without emitting either builtin. */
   return shader->entry && shader->types && shader->functions && shader->index_decoration &&
          (!shader->geometry || shader->triangle_output) &&
          !(shader->clip_capability && shader->clip_builtin) &&
          !(shader->cull_capability && shader->cull_builtin) &&
          (!shader->combined_index_capability || !shader->has_layer);
}

static bool
find_outputs(struct viewport_shader *shader)
{
   const uint32_t *entry = shader->entry;
   const char *name = (const char *)(entry + 3);
   const char *end = memchr(name, 0, (words(entry) - 3) * sizeof(*entry));
   if (!end)
      return false;

   const uint32_t index_id = shader->index_decoration[1];
   shader->position_member = UINT32_MAX;
   for (const uint32_t *id = entry + 4 + (end - name) / sizeof(*entry);
        id < entry + words(entry); ++id) {
      const uint32_t *var = declaration(shader, SpvOpVariable, 2, *id);
      if (!var || words(var) != 4 || var[3] != SpvStorageClassOutput)
         continue;
      const uint32_t *ptr = declaration(shader, SpvOpTypePointer, 1, var[1]);
      if (!ptr || words(ptr) != 4)
         return false;
      if (*id == index_id) {
         shader->index = var;
         shader->index_type = ptr[3];
      }
      for (const uint32_t *op = shader->code + HEADER_WORDS; op < shader->types; op += words(op)) {
         if (opcode(op) == SpvOpDecorate && words(op) == 4 && op[1] == *id &&
             op[2] == SpvDecorationBuiltIn && op[3] == SpvBuiltInPosition) {
            shader->position = var;
            shader->position_type = ptr[3];
         }
         if (opcode(op) == SpvOpMemberDecorate && words(op) == 5 && op[1] == ptr[3] &&
             op[3] == SpvDecorationBuiltIn && op[4] == SpvBuiltInPosition) {
            const uint32_t *block = declaration(shader, SpvOpTypeStruct, 1, ptr[3]);
            if (!block || words(block) < 2 || op[2] >= words(block) - 2)
               return false;
            shader->position = var;
            shader->position_type = block[2 + op[2]];
            shader->position_member = op[2];
         }
      }
   }
   if (!shader->index || !shader->position)
      return false;

   const uint32_t *index = declaration(shader, SpvOpTypeInt, 1, shader->index_type);
   const uint32_t *vec4 = declaration(shader, SpvOpTypeVector, 1, shader->position_type);
   if (!index || words(index) != 4 || index[2] != 32 || !vec4 || words(vec4) != 4 || vec4[3] != 4)
      return false;
   const uint32_t *scalar = declaration(shader, SpvOpTypeFloat, 1, vec4[2]);
   if (!scalar || words(scalar) != 3 || scalar[2] != 32)
      return false;
   shader->float_type = scalar[1];
   return true;
}

static bool
is_direct_index(const struct viewport_shader *shader)
{
   /* Changing storage class is valid for ordinary loads and stores. This
    * deliberately skips shaders passing the output pointer through an alias.
    */
   const uint32_t index = shader->index[2];
   for (const uint32_t *op = shader->functions; op < shader->end; op += words(op)) {
      const SpvOp kind = opcode(op);
      if (kind == SpvOpLine)
         continue;
      for (uint32_t i = 1; i < words(op); ++i) {
         if (op[i] != index || (kind == SpvOpStore && i == 1) ||
             (kind == SpvOpLoad && i == 3))
            continue;
         return false;
      }
   }
   return true;
}

struct writer {
   uint32_t *code;
   size_t size, capacity;
   uint32_t bound;
   VkResult result;
};

static uint32_t
next_id(struct writer *writer)
{
   if (writer->bound >= MAX_SPIRV_BOUND)
      writer->result = VK_ERROR_FEATURE_NOT_PRESENT;
   return writer->bound++;
}

static void
append(struct writer *writer, const uint32_t *data, size_t count)
{
   if (writer->result != VK_SUCCESS)
      return;
   if (count > SIZE_MAX / sizeof(uint32_t) - writer->size) {
      writer->result = VK_ERROR_OUT_OF_HOST_MEMORY;
      return;
   }
   const size_t end = writer->size + count;
   if (end > writer->capacity) {
      const size_t growth = writer->capacity <= SIZE_MAX / sizeof(uint32_t) / 2
         ? 2 * writer->capacity : end;
      const size_t capacity = end > growth ? end : growth;
      uint32_t *new_code = realloc(writer->code, capacity * sizeof(uint32_t));
      if (!new_code) {
         writer->result = VK_ERROR_OUT_OF_HOST_MEMORY;
         return;
      }
      writer->code = new_code;
      writer->capacity = capacity;
   }
   memcpy(writer->code + writer->size, data, count * sizeof(uint32_t));
   writer->size = end;
}

static void
emit(struct writer *writer, SpvOp kind, const uint32_t *operands, uint32_t count)
{
   const uint32_t op = ((count + 1) << SpvWordCountShift) | kind;
   append(writer, &op, 1);
   append(writer, operands, count);
}

#define EMIT(w, op, ...) do { \
   const uint32_t operands[] = { __VA_ARGS__ }; \
   emit(w, SpvOp##op, operands, sizeof(operands) / sizeof(operands[0])); \
} while (0)

struct transform_ids {
   uint32_t view, array, block, uniform_pointer, uniform_vec4, table;
   uint32_t private_index, position_pointer, clip_array, clip_pointer, clip_output;
   uint32_t uint_type, bool_type, member, unsigned_values[3], table_count, clip_count;
   uint32_t zero_f, minus_one;
};

static void
allocate_ids(struct writer *w, const struct viewport_shader *shader, struct transform_ids *ids)
{
   ids->view = next_id(w);
   ids->array = next_id(w);
   ids->block = next_id(w);
   ids->uniform_pointer = next_id(w);
   ids->table = next_id(w);
   ids->clip_array = next_id(w);
   ids->clip_pointer = next_id(w);
   ids->clip_output = next_id(w);
   ids->table_count = next_id(w);
   ids->clip_count = next_id(w);
   ids->zero_f = next_id(w);
   ids->minus_one = next_id(w);
   ids->bool_type = shader->bool_type ? shader->bool_type : next_id(w);
   ids->uint_type = shader->uint_type ? shader->uint_type : next_id(w);
   for (unsigned i = 0; i < 3; ++i)
      ids->unsigned_values[i] = next_id(w);

   ids->uniform_vec4 = pointer_type(shader, SpvStorageClassUniform, shader->position_type);
   ids->private_index = pointer_type(shader, SpvStorageClassPrivate, shader->index_type);
   ids->position_pointer = pointer_type(shader, SpvStorageClassOutput, shader->position_type);
   if (!ids->uniform_vec4)
      ids->uniform_vec4 = next_id(w);
   if (!ids->private_index)
      ids->private_index = next_id(w);
   if (shader->position_member != UINT32_MAX) {
      if (!ids->position_pointer)
         ids->position_pointer = next_id(w);
      ids->member = shader->position_member < 3 ? ids->unsigned_values[shader->position_member]
                                                : next_id(w);
   }
}

static void
emit_annotations(struct writer *w, const struct transform_ids *ids, uint32_t set, uint32_t binding)
{
   EMIT(w, Decorate, ids->clip_output, SpvDecorationBuiltIn, SpvBuiltInClipDistance);
   EMIT(w, Decorate, ids->table, SpvDecorationDescriptorSet, set);
   EMIT(w, Decorate, ids->table, SpvDecorationBinding, binding);
   EMIT(w, Decorate, ids->block, SpvDecorationBlock);
   EMIT(w, MemberDecorate, ids->block, 0, SpvDecorationOffset, 0);
   EMIT(w, Decorate, ids->array, SpvDecorationArrayStride, sizeof(struct vn_viewport_transform));
   EMIT(w, MemberDecorate, ids->view, 0, SpvDecorationOffset, offsetof(struct vn_viewport_transform, xy));
   EMIT(w, MemberDecorate, ids->view, 1, SpvDecorationOffset, offsetof(struct vn_viewport_transform, clip));
   EMIT(w, MemberDecorate, ids->view, 2, SpvDecorationOffset, offsetof(struct vn_viewport_transform, depth));
}

static void
emit_globals(struct writer *w, const struct viewport_shader *shader, const struct transform_ids *ids)
{
   const uint32_t vec4 = shader->position_type;
   if (!shader->uint_type)
      EMIT(w, TypeInt, ids->uint_type, 32, 0);
   if (!shader->bool_type)
      EMIT(w, TypeBool, ids->bool_type);
   for (uint32_t i = 0; i < 3; ++i)
      EMIT(w, Constant, ids->uint_type, ids->unsigned_values[i], i);
   if (shader->position_member != UINT32_MAX && shader->position_member >= 3)
      EMIT(w, Constant, ids->uint_type, ids->member, shader->position_member);
   EMIT(w, Constant, ids->uint_type, ids->table_count, MESA_VK_MAX_VIEWPORTS);
   EMIT(w, Constant, ids->uint_type, ids->clip_count, CLIP_PLANES);
   EMIT(w, Constant, shader->float_type, ids->zero_f, 0);
   EMIT(w, Constant, shader->float_type, ids->minus_one, 0xbf800000);
   EMIT(w, TypeArray, ids->clip_array, shader->float_type, ids->clip_count);
   EMIT(w, TypePointer, ids->clip_pointer, SpvStorageClassOutput, ids->clip_array);
   EMIT(w, TypeStruct, ids->view, vec4, vec4, vec4);
   EMIT(w, TypeArray, ids->array, ids->view, ids->table_count);
   EMIT(w, TypeStruct, ids->block, ids->array);
   EMIT(w, TypePointer, ids->uniform_pointer, SpvStorageClassUniform, ids->block);
   if (!pointer_type(shader, SpvStorageClassUniform, vec4))
      EMIT(w, TypePointer, ids->uniform_vec4, SpvStorageClassUniform, vec4);
   if (!pointer_type(shader, SpvStorageClassPrivate, shader->index_type))
      EMIT(w, TypePointer, ids->private_index, SpvStorageClassPrivate, shader->index_type);
   if (shader->position_member != UINT32_MAX && !pointer_type(shader, SpvStorageClassOutput, vec4))
      EMIT(w, TypePointer, ids->position_pointer, SpvStorageClassOutput, vec4);

   EMIT(w, Variable, ids->private_index, shader->index[2], SpvStorageClassPrivate);
   EMIT(w, Variable, ids->uniform_pointer, ids->table, SpvStorageClassUniform);
   EMIT(w, Variable, ids->clip_pointer, ids->clip_output, SpvStorageClassOutput);
}

static uint32_t
emit_binary(struct writer *w, SpvOp op, uint32_t type, uint32_t a, uint32_t b)
{
   const uint32_t id = next_id(w);
   const uint32_t operands[] = { type, id, a, b };
   emit(w, op, operands, 4);
   return id;
}

static uint32_t
emit_extract(struct writer *w, uint32_t type, uint32_t vector, uint32_t component)
{
   return emit_binary(w, SpvOpCompositeExtract, type, vector, component);
}

static uint32_t
emit_scaled(struct writer *w, uint32_t f, uint32_t value, uint32_t homogeneous,
            uint32_t scale, uint32_t bias)
{
   const uint32_t a = emit_binary(w, SpvOpFMul, f, value, scale);
   const uint32_t b = emit_binary(w, SpvOpFMul, f, homogeneous, bias);
   return emit_binary(w, SpvOpFAdd, f, a, b);
}

static void
emit_position(struct writer *w, const struct viewport_shader *shader, const struct transform_ids *ids)
{
   const uint32_t vec4 = shader->position_type;
   const uint32_t f = shader->float_type;
   const uint32_t index = next_id(w);
   EMIT(w, Load, shader->index_type, index, shader->index[2]);

   uint32_t components[3];
   for (unsigned i = 0; i < 3; ++i) {
      const uint32_t ptr = next_id(w);
      components[i] = next_id(w);
      EMIT(w, AccessChain, ids->uniform_vec4, ptr, ids->table, ids->unsigned_values[0],
           index, ids->unsigned_values[i]);
      EMIT(w, Load, vec4, components[i], ptr);
   }

   uint32_t position = shader->position[2];
   if (shader->position_member != UINT32_MAX) {
      position = next_id(w);
      EMIT(w, AccessChain, ids->position_pointer, position, shader->position[2], ids->member);
   }
   const uint32_t original = next_id(w);
   EMIT(w, Load, vec4, original, position);
   const uint32_t x = emit_extract(w, f, original, 0), y = emit_extract(w, f, original, 1);
   const uint32_t z = emit_extract(w, f, original, 2), h = emit_extract(w, f, original, 3);
   const uint32_t clip = components[1];
   uint32_t planes[CLIP_PLANES];
   for (unsigned i = 0; i < 4; ++i) {
      const uint32_t coord = i < 2 ? x : y;
      const uint32_t edge = emit_extract(w, f, clip, i);
      const uint32_t weighted = emit_binary(w, SpvOpFMul, f, edge, h);
      planes[i] = i % 2 ? emit_binary(w, SpvOpFSub, f, weighted, coord)
                        : emit_binary(w, SpvOpFSub, f, coord, weighted);
   }
   planes[4] = z;
   planes[5] = emit_binary(w, SpvOpFSub, f, h, z);
   const uint32_t depth = components[2];
   const uint32_t nonempty = emit_binary(w, SpvOpFOrdGreaterThan, ids->bool_type,
                                        emit_extract(w, f, depth, 2), ids->zero_f);
   const uint32_t clip_first = next_id(w);
   EMIT(w, Select, f, clip_first, nonempty, planes[0], ids->minus_one);
   const uint32_t distances = next_id(w);
   EMIT(w, CompositeConstruct, ids->clip_array, distances,
        clip_first, planes[1], planes[2], planes[3], planes[4], planes[5]);
   EMIT(w, Store, ids->clip_output, distances);

   const uint32_t xy = components[0];
   const uint32_t x_scale = emit_extract(w, f, xy, 0), y_scale = emit_extract(w, f, xy, 1);
   const uint32_t x_bias = emit_extract(w, f, xy, 2), y_bias = emit_extract(w, f, xy, 3);
   const uint32_t z_scale = emit_extract(w, f, depth, 0), z_bias = emit_extract(w, f, depth, 1);
   const uint32_t mapped_x = emit_scaled(w, f, x, h, x_scale, x_bias);
   const uint32_t mapped_y = emit_scaled(w, f, y, h, y_scale, y_bias);
   const uint32_t mapped_z = emit_scaled(w, f, z, h, z_scale, z_bias);
   const uint32_t mapped = next_id(w);
   EMIT(w, CompositeConstruct, vec4, mapped, mapped_x, mapped_y, mapped_z, h);
   EMIT(w, Store, position, mapped);
}

static void
emit_entry(struct writer *w, const struct viewport_shader *shader, const struct transform_ids *ids)
{
   const uint32_t *entry = shader->entry;
   const bool all_storage_classes = shader->code[1] >= 0x00010400;
   if (all_storage_classes) {
      const uint32_t op = ((words(entry) + 2) << SpvWordCountShift) | SpvOpEntryPoint;
      append(w, &op, 1);
      append(w, entry + 1, words(entry) - 1);
      append(w, &ids->table, 1);
   } else {
      /* Older SPIR-V only lists inputs and outputs. Replace the former
       * viewport index output with the new clip distance output.
       */
      append(w, entry, 1);
      const char *name = (const char *)(entry + 3);
      const uint32_t first_interface = 4 + strlen(name) / sizeof(*entry);
      append(w, entry + 1, first_interface - 1);
      for (uint32_t i = first_interface; i < words(entry); ++i)
         if (entry[i] != shader->index[2])
            append(w, entry + i, 1);
   }
   append(w, &ids->clip_output, 1);
}

static bool
is_viewport_extension(const uint32_t *op)
{
   const char name[] = "SPV_EXT_shader_viewport_index_layer";
   return opcode(op) == SpvOpExtension && (words(op) - 1) * sizeof(*op) >= sizeof(name) &&
          !memcmp(op + 1, name, sizeof(name));
}

VkResult
vn_viewport_lower(const VkShaderModuleCreateInfo *source, uint32_t set, uint32_t binding,
                  VkShaderModuleCreateInfo *lowered)
{
   struct viewport_shader shader = {0};
   if (!parse_module(source, &shader) || !find_outputs(&shader) || !is_direct_index(&shader))
      return VK_NOT_READY;

   struct writer writer = { .bound = shader.code[3] };
   struct transform_ids ids = {0};
   allocate_ids(&writer, &shader, &ids);
   append(&writer, shader.code, HEADER_WORDS);
   if (!shader.clip_capability)
      EMIT(&writer, Capability, SpvCapabilityClipDistance);

   bool in_entry = false, injected = false;
   for (const uint32_t *op = shader.code + HEADER_WORDS; op < shader.end; op += words(op)) {
      const SpvOp kind = opcode(op);
      if (op == shader.types)
         emit_annotations(&writer, &ids, set, binding);
      if (op == shader.functions)
         emit_globals(&writer, &shader, &ids);
      if (kind == SpvOpFunction)
         in_entry = words(op) == 5 && op[2] == shader.entry[2];
      else if (kind == SpvOpFunctionEnd)
         in_entry = false;

      if ((shader.geometry && kind == SpvOpEmitVertex) ||
          (!shader.geometry && in_entry && kind == SpvOpReturn)) {
         emit_position(&writer, &shader, &ids);
         injected = true;
      }

      if (op == shader.entry) {
         emit_entry(&writer, &shader, &ids);
      } else if (op != shader.index &&
                 !is_viewport_extension(op) &&
                 !(kind == SpvOpDecorate && words(op) >= 3 && op[1] == shader.index[2]) &&
                 !(kind == SpvOpCapability && words(op) == 2 &&
                   (op[1] == SpvCapabilityMultiViewport || op[1] == SpvCapabilityShaderViewportIndex ||
                    op[1] == SpvCapabilityShaderViewportIndexLayerEXT))) {
         append(&writer, op, words(op));
      }
   }

   if (writer.result != VK_SUCCESS || !injected) {
      free(writer.code);
      return writer.result == VK_SUCCESS ? VK_NOT_READY : writer.result;
   }
   writer.code[3] = writer.bound;
   *lowered = *source;
   lowered->pCode = writer.code;
   lowered->codeSize = writer.size * sizeof(uint32_t);
   return VK_SUCCESS;
}

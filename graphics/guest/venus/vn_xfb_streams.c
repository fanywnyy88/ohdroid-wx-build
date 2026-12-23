/* SPDX-License-Identifier: MIT */
#include "vn_xfb_streams.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "compiler/spirv/spirv.h"

#define STREAM_COUNT 4
#define MAX_OUTPUT_LOCATIONS 128

_Static_assert(sizeof(struct vn_xfb_scatter_slot) == 16, "XFB std430 slot stride");
_Static_assert(sizeof(struct vn_xfb_stream_field) == 16, "XFB std430 field stride");
_Static_assert(sizeof(struct vn_xfb_query_value) == 16, "XFB query feedback result size");
_Static_assert(offsetof(struct vn_xfb_scatter_control, next_bytes) == 16, "XFB std430 next counter offset");
_Static_assert(offsetof(struct vn_xfb_scatter_control, queries) == 32, "XFB std430 query offset");
_Static_assert(offsetof(struct vn_xfb_scatter_control, record_words) == 96, "XFB std430 record offset");
_Static_assert(offsetof(struct vn_xfb_scatter_control, native_query_stream) == 116, "XFB std430 query mode offset");
_Static_assert(offsetof(struct vn_xfb_scatter_control, slots) == 128, "XFB std430 slot offset");
_Static_assert(offsetof(struct vn_xfb_scatter_control, needed) == 192, "XFB std430 needed offset");
_Static_assert(offsetof(struct vn_xfb_scatter_control, written) == 208, "XFB std430 written offset");
_Static_assert(offsetof(struct vn_xfb_scatter_control, fields) == 224, "XFB std430 field offset");

struct point_shader {
   const uint32_t *code;
   const uint32_t *end;
   const uint32_t *entry;
   const uint32_t *function;
   const uint32_t *interfaces;
   uint32_t uint_type;
   uint32_t uint_output_type;
   uint32_t position;
   uint32_t position_member;
   uint32_t position_type;
   uint32_t position_scalar;
   uint32_t position_pointer;
   uint32_t tag_location;
   uint32_t fields[VN_XFB_STREAM_FIELD_COUNT];
   uint32_t field_types[VN_XFB_STREAM_FIELD_COUNT];
   size_t emit_count;
   struct vn_xfb_stream_layout layout;
};

static uint32_t
op(const uint32_t *word)
{
   return *word & 0xffff;
}

static uint32_t
words(const uint32_t *word)
{
   return *word >> 16;
}

static const uint32_t *
find_decl(const struct point_shader *shader, SpvOp opcode, uint32_t id_index, uint32_t id)
{
   for (const uint32_t *w = shader->code + 5; w < shader->function; w += words(w)) {
      if (op(w) == opcode && words(w) > id_index && w[id_index] == id)
         return w;
   }
   return NULL;
}

static const uint32_t *
decoration(const struct point_shader *shader, uint32_t id, SpvDecoration decoration)
{
   for (const uint32_t *w = shader->code + 5; w < shader->function; w += words(w)) {
      if (op(w) == SpvOpDecorate && words(w) == 4 && w[1] == id && w[2] == decoration)
         return w;
   }
   return NULL;
}

static uint32_t
scalar_words(const struct point_shader *shader, uint32_t type)
{
   const uint32_t *decl = find_decl(shader, SpvOpTypeFloat, 1, type);
   if (!decl)
      decl = find_decl(shader, SpvOpTypeInt, 1, type);
   return decl && words(decl) >= 3 && decl[2] == 32;
}

static uint32_t
value_words(const struct point_shader *shader, uint32_t type)
{
   const uint32_t *vec = find_decl(shader, SpvOpTypeVector, 1, type);
   if (!vec)
      return scalar_words(shader, type);
   return words(vec) == 4 && vec[3] >= 2 && vec[3] <= 4 &&
          scalar_words(shader, vec[2]) ? vec[3] : 0;
}

static uint32_t
output_words(const struct point_shader *shader, const uint32_t *variable)
{
   const uint32_t *ptr = find_decl(shader, SpvOpTypePointer, 1, variable[1]);
   return ptr && words(ptr) == 4 && ptr[2] == SpvStorageClassOutput ?
      value_words(shader, ptr[3]) : 0;
}

static uint32_t
stream_number(const struct point_shader *shader, const uint32_t *emit)
{
   if (op(emit) == SpvOpEmitVertex || op(emit) == SpvOpEndPrimitive)
      return words(emit) == 1 ? 0 : STREAM_COUNT;
   if (words(emit) != 2)
      return STREAM_COUNT;
   const uint32_t *constant = find_decl(shader, SpvOpConstant, 2, emit[1]);
   if (constant && words(constant) == 4 && scalar_words(shader, constant[1]))
      return constant[3];
   return STREAM_COUNT;
}

bool
vn_xfb_shader_has_multistream(const VkShaderModuleCreateInfo *info)
{
   const uint32_t *code = info->pCode;
   if (!code || info->codeSize % sizeof(*code) || info->codeSize < 5 * sizeof(*code) ||
       code[0] != SpvMagicNumber)
      return false;

   struct point_shader shader = { .code = code, .end = code + info->codeSize / sizeof(*code) };
   bool streams = false, nonzero = false;
   for (const uint32_t *w = code + 5; w < shader.end; w += words(w)) {
      if (!words(w) || words(w) > shader.end - w)
         return false;
      if (op(w) == SpvOpCapability && words(w) == 2)
         streams |= w[1] == SpvCapabilityGeometryStreams;
      if (!streams && op(w) == SpvOpMemoryModel)
         return false;
      if (op(w) == SpvOpFunction && !shader.function)
         shader.function = w;
      if (op(w) == SpvOpDecorate && words(w) == 4 && w[2] == SpvDecorationStream)
         nonzero |= w[3] != 0;
      if (op(w) == SpvOpMemberDecorate && words(w) == 5 && w[3] == SpvDecorationStream)
         nonzero |= w[4] != 0;
      if (shader.function && (op(w) == SpvOpEmitStreamVertex || op(w) == SpvOpEndStreamPrimitive))
         nonzero |= stream_number(&shader, w) != 0;
   }
   return streams && nonzero;
}

static bool
parse_shader(struct point_shader *shader, const char *name)
{
   bool geometry_streams = false;
   for (const uint32_t *w = shader->code + 5; w < shader->end; w += words(w)) {
      if (!words(w) || words(w) > shader->end - w)
         return false;
      switch (op(w)) {
      case SpvOpCapability:
         geometry_streams |= words(w) == 2 && w[1] == SpvCapabilityGeometryStreams;
         break;
      case SpvOpEntryPoint: {
         /* The rewrite changes shared functions and module capabilities. */
         if (shader->entry || words(w) < 4 || w[1] != SpvExecutionModelGeometry)
            return false;
         const char *end = memchr(w + 3, 0, (words(w) - 3) * sizeof(uint32_t));
         if (!end || strcmp((const char *)(w + 3), name))
            return false;
         shader->entry = w;
         shader->interfaces = w + 4 + (end - (const char *)(w + 3)) / sizeof(uint32_t);
         break;
      }
      case SpvOpTypeInt:
         if (words(w) == 4 && w[2] == 32 && w[3] == 0)
            shader->uint_type = w[1];
         break;
      case SpvOpTypePointer:
         if (shader->uint_type && words(w) == 4 &&
             w[2] == SpvStorageClassOutput && w[3] == shader->uint_type)
            shader->uint_output_type = w[1];
         break;
      case SpvOpFunction:
         if (!shader->function)
            shader->function = w;
         break;
      case SpvOpMemberDecorate:
         if (words(w) < 4 || w[3] == SpvDecorationStream || w[3] == SpvDecorationXfbBuffer ||
             w[3] == SpvDecorationXfbStride || w[3] == SpvDecorationLocation)
            return false;
         break;
      case SpvOpGroupDecorate:
      case SpvOpGroupMemberDecorate:
      case SpvOpDecorateId:
         return false;
      }
   }
   if (!geometry_streams || !shader->entry || !shader->function)
      return false;

   bool xfb = false, points = false, input_primitive = false, nonzero_stream = false;
   shader->layout.invocations = 1;
   for (const uint32_t *w = shader->entry; w < shader->end; w += words(w)) {
      if (op(w) == SpvOpExecutionMode && words(w) >= 3 && w[1] == shader->entry[2]) {
         xfb |= w[2] == SpvExecutionModeXfb;
         points |= w[2] == SpvExecutionModeOutputPoints;
         input_primitive |= w[2] >= SpvExecutionModeInputPoints &&
                            w[2] <= SpvExecutionModeInputTrianglesAdjacency;
         if (words(w) == 4 && w[2] == SpvExecutionModeOutputVertices)
            shader->layout.max_vertices = w[3];
         if (words(w) == 4 && w[2] == SpvExecutionModeInvocations)
            shader->layout.invocations = w[3];
      }
      if (op(w) == SpvOpEmitVertex || op(w) == SpvOpEmitStreamVertex ||
          op(w) == SpvOpEndPrimitive || op(w) == SpvOpEndStreamPrimitive) {
         uint32_t stream = stream_number(shader, w);
         if (stream >= STREAM_COUNT)
            return false;
         if (op(w) == SpvOpEmitVertex || op(w) == SpvOpEmitStreamVertex) {
            nonzero_stream |= stream != 0;
            shader->layout.stream_mask |= 1u << stream;
            ++shader->emit_count;
         }
      }
   }
   return xfb && points && input_primitive && nonzero_stream &&
          shader->layout.max_vertices && shader->layout.invocations;
}

static bool
add_field(struct point_shader *shader, const uint32_t *var, uint32_t buffer, uint32_t stream,
          uint32_t offset, uint32_t stride, uint32_t size)
{
   struct vn_xfb_stream_layout *layout = &shader->layout;
   if (buffer >= VN_XFB_STREAM_BUFFER_COUNT || stream >= STREAM_COUNT || !size ||
       offset % 4 || stride % 4 || offset > stride || size > (stride - offset) / 4 ||
       layout->field_count == VN_XFB_STREAM_FIELD_COUNT)
      return false;

   struct vn_xfb_stream_buffer *target = &layout->buffers[buffer];
   if (target->stride_words && (target->stream != stream || target->stride_words != stride / 4))
      return false;
   target->stream = stream;
   target->stride_words = stride / 4;
   uint32_t target_word = offset / 4;
   for (uint32_t i = 0; i < layout->field_count; ++i) {
      const struct vn_xfb_stream_field *field = &layout->fields[i];
      if (field->buffer == buffer && target_word < field->target_word + field->word_count &&
          field->target_word < target_word + size)
         return false;
   }

   const uint32_t *ptr = find_decl(shader, SpvOpTypePointer, 1, var[1]);
   shader->fields[layout->field_count] = var[2];
   shader->field_types[layout->field_count] = ptr[3];
   layout->fields[layout->field_count++] = (struct vn_xfb_stream_field) {
      .buffer = buffer,
      .source_word = layout->record_words,
      .target_word = target_word,
      .word_count = size,
   };
   layout->record_words += size;
   return true;
}

static bool
has_xfb_member_offsets(const struct point_shader *shader, const uint32_t *var)
{
   const uint32_t *ptr = find_decl(shader, SpvOpTypePointer, 1, var[1]);
   if (!ptr || words(ptr) != 4)
      return false;
   for (const uint32_t *w = shader->code + 5; w < shader->function; w += words(w)) {
      if (op(w) == SpvOpMemberDecorate && words(w) == 5 && w[1] == ptr[3] && w[3] == SpvDecorationOffset)
         return true;
   }
   return false;
}

static bool
layout_outputs(struct point_shader *shader, uint32_t location_limit, uint32_t stride_limit)
{
   /* Require a free whole location for the tag. Separate scalar/vector XFB
    * outputs cover DXVK's stream declarations. Blocks and member captures
    * need their own mapping.
    */
   uint8_t occupied[MAX_OUTPUT_LOCATIONS] = { 0 };
   if (location_limit > MAX_OUTPUT_LOCATIONS)
      location_limit = MAX_OUTPUT_LOCATIONS;
   shader->layout.record_words = 1;
   for (const uint32_t *id = shader->interfaces; id < shader->entry + words(shader->entry); ++id) {
      const uint32_t *var = find_decl(shader, SpvOpVariable, 2, *id);
      if (!var || words(var) < 4 || var[3] != SpvStorageClassOutput)
         continue;

      const uint32_t *loc = decoration(shader, *id, SpvDecorationLocation);
      const uint32_t *component = decoration(shader, *id, SpvDecorationComponent);
      const uint32_t *offset = decoration(shader, *id, SpvDecorationOffset);
      const uint32_t *buffer = decoration(shader, *id, SpvDecorationXfbBuffer);
      const uint32_t *stride = decoration(shader, *id, SpvDecorationXfbStride);
      const uint32_t *stream = decoration(shader, *id, SpvDecorationStream);
      const uint32_t size = output_words(shader, var);
      if (loc) {
         const uint32_t first = component ? component[3] : 0;
         if (loc[3] >= location_limit || first >= 4 || !size || size > 4 - first)
            return false;
         const uint8_t mask = ((1u << size) - 1u) << first;
         if (occupied[loc[3]] & mask)
            return false;
         occupied[loc[3]] |= mask;
      }
      if (!offset) {
         /* Compilers also emit default XFB decorations on gl_PerVertex.
          * Only members with explicit offsets would contribute records.
          */
         if ((buffer || stride) && has_xfb_member_offsets(shader, var))
            return false;
         continue;
      }
      if (!loc || !buffer || !stride ||
          !add_field(shader, var, buffer[3], stream ? stream[3] : 0, offset[3], stride[3], size))
         return false;
   }
   while (shader->tag_location < location_limit && occupied[shader->tag_location])
      ++shader->tag_location;
   return shader->layout.field_count && shader->layout.record_words <= stride_limit / 4 &&
          shader->tag_location < location_limit;
}

static void
find_position(struct point_shader *shader, uint32_t variable, uint32_t type, const uint32_t *block)
{
   uint32_t member = UINT32_MAX;
   if (block) {
      for (const uint32_t *w = shader->code + 5; w < shader->function; w += words(w)) {
         if (op(w) == SpvOpMemberDecorate && words(w) == 5 && w[1] == type &&
             w[3] == SpvDecorationBuiltIn && w[4] == SpvBuiltInPosition && w[2] < words(block) - 2) {
            member = w[2];
            break;
         }
      }
      if (member == UINT32_MAX)
         return;
      type = block[2 + member];
   } else {
      const uint32_t *builtin = decoration(shader, variable, SpvDecorationBuiltIn);
      if (!builtin || builtin[3] != SpvBuiltInPosition)
         return;
   }
   const uint32_t *vec = find_decl(shader, SpvOpTypeVector, 1, type);
   if (!vec || words(vec) != 4 || vec[3] != 4)
      return;
   const uint32_t *scalar = find_decl(shader, SpvOpTypeFloat, 1, vec[2]);
   if (!scalar || words(scalar) != 3 || scalar[2] != 32)
      return;
   shader->position = variable;
   shader->position_member = member;
   shader->position_type = type;
   shader->position_scalar = vec[2];
}

static bool
prepare_rasterization(struct point_shader *shader, const struct vn_xfb_raster_limits *limits)
{
   for (const uint32_t *w = shader->code + 5; w < shader->function; w += words(w)) {
      if (op(w) == SpvOpCapability && words(w) == 2 && w[1] == SpvCapabilityCullDistance)
         return false;
   }

   /* Count the stream tag and original outputs, including gl_PerVertex. */
   uint32_t components = 1;
   for (const uint32_t *id = shader->interfaces; id < shader->entry + words(shader->entry); ++id) {
      const uint32_t *var = find_decl(shader, SpvOpVariable, 2, *id);
      if (!var || words(var) < 4 || var[3] != SpvStorageClassOutput)
         continue;
      const uint32_t *ptr = find_decl(shader, SpvOpTypePointer, 1, var[1]);
      if (!ptr || words(ptr) != 4 || ptr[2] != SpvStorageClassOutput)
         return false;
      const uint32_t *block = find_decl(shader, SpvOpTypeStruct, 1, ptr[3]);
      find_position(shader, *id, ptr[3], block);
      const uint32_t *first = block ? block + 2 : ptr + 3;
      const uint32_t *end = block ? block + words(block) : ptr + 4;
      for (const uint32_t *type = first; type < end; ++type) {
         const uint32_t size = value_words(shader, *type);
         if (!size || components > limits->output_components || size > limits->output_components - components)
            return false;
         components += size;
      }
   }
   if (!shader->position || components > limits->output_components ||
       components > limits->total_output_components / shader->layout.max_vertices)
      return false;

   if (shader->position_member != UINT32_MAX) {
      for (const uint32_t *w = shader->code + 5; w < shader->function; w += words(w)) {
         if (op(w) == SpvOpTypePointer && words(w) == 4 && w[2] == SpvStorageClassOutput &&
             w[3] == shader->position_type) {
            shader->position_pointer = w[1];
            break;
         }
      }
   }
   shader->layout.rasterizes = true;
   return true;
}

static uint32_t
instruction(SpvOp opcode, uint32_t count)
{
   return (count << 16) | opcode;
}

static uint32_t *
write_decoration(uint32_t *out, uint32_t id, SpvDecoration decoration, uint32_t value)
{
   *out++ = instruction(SpvOpDecorate, 4);
   *out++ = id;
   *out++ = decoration;
   *out++ = value;
   return out;
}

static uint32_t *
write_declarations(uint32_t *out, const struct point_shader *shader,
                   uint32_t uint_type, uint32_t uint_ptr, uint32_t tag,
                   uint32_t first_stream, uint32_t first_zero)
{
   if (!shader->uint_type) {
      *out++ = instruction(SpvOpTypeInt, 4);
      *out++ = uint_type;
      *out++ = 32;
      *out++ = 0;
   }
   if (!shader->uint_output_type) {
      *out++ = instruction(SpvOpTypePointer, 4);
      *out++ = uint_ptr;
      *out++ = SpvStorageClassOutput;
      *out++ = uint_type;
   }
   for (uint32_t stream = 0; stream < STREAM_COUNT; ++stream) {
      *out++ = instruction(SpvOpConstant, 4);
      *out++ = uint_type;
      *out++ = first_stream + stream;
      *out++ = stream;
   }
   for (uint32_t i = 0; i < shader->layout.field_count; ++i) {
      *out++ = instruction(SpvOpConstantNull, 3);
      *out++ = shader->field_types[i];
      *out++ = first_zero + i;
   }
   *out++ = instruction(SpvOpVariable, 4);
   *out++ = uint_ptr;
   *out++ = tag;
   *out++ = SpvStorageClassOutput;
   return out;
}

enum position_id {
   POSITION_ZERO,
   POSITION_ONE,
   POSITION_TWO,
   POSITION_CLIPPED,
   POSITION_MEMBER,
   POSITION_POINTER,
   POSITION_ID_COUNT,
};

static uint32_t *
write_clipped_position(uint32_t *out, const struct point_shader *shader, uint32_t position, uint32_t uint_type)
{
   const uint32_t scalar = shader->position_scalar;
   const uint32_t decls[] = {
      instruction(SpvOpConstant, 4), scalar, position + POSITION_ZERO, 0,
      instruction(SpvOpConstant, 4), scalar, position + POSITION_ONE, 0x3f800000,
      instruction(SpvOpConstant, 4), scalar, position + POSITION_TWO, 0x40000000,
      instruction(SpvOpConstantComposite, 7), shader->position_type, position + POSITION_CLIPPED,
      position + POSITION_TWO, position + POSITION_ZERO, position + POSITION_ZERO, position + POSITION_ONE,
   };
   memcpy(out, decls, sizeof(decls));
   out += sizeof(decls) / sizeof(*decls);

   if (shader->position_member != UINT32_MAX) {
      *out++ = instruction(SpvOpConstant, 4);
      *out++ = uint_type;
      *out++ = position + POSITION_MEMBER;
      *out++ = shader->position_member;
      if (!shader->position_pointer) {
         *out++ = instruction(SpvOpTypePointer, 4);
         *out++ = position + POSITION_POINTER;
         *out++ = SpvStorageClassOutput;
         *out++ = shader->position_type;
      }
   }
   return out;
}

static uint32_t *
rewrite_shader(const struct point_shader *shader, uint32_t selected_stream, uint32_t *code)
{
   memcpy(code, shader->code, 5 * sizeof(*code));
   uint32_t uint_type = shader->uint_type ? shader->uint_type : code[3]++;
   uint32_t uint_ptr = shader->uint_output_type ? shader->uint_output_type : code[3]++;
   uint32_t tag = code[3]++;
   uint32_t first_stream = code[3];
   uint32_t first_zero = first_stream + STREAM_COUNT;
   code[3] = first_zero + shader->layout.field_count;
   const uint32_t position = code[3];
   const bool rasterizes = shader->layout.rasterizes;
   if (rasterizes)
      code[3] += POSITION_ID_COUNT;

   uint32_t *out = code + 5;
   uint32_t stride = shader->layout.record_words * 4;
   bool decorations_written = false;
   for (const uint32_t *w = shader->code + 5; w < shader->end; w += words(w)) {
      if (w == shader->function) {
         out = write_declarations(out, shader, uint_type, uint_ptr, tag, first_stream, first_zero);
         if (rasterizes)
            out = write_clipped_position(out, shader, position, uint_type);
      }
      if (w == shader->entry) {
         *out++ = instruction(SpvOpEntryPoint, words(w) + 1);
         memcpy(out, w + 1, (words(w) - 1) * sizeof(*out));
         out += words(w) - 1;
         *out++ = tag;
         continue;
      }
      if (op(w) == SpvOpCapability && words(w) == 2 && w[1] == SpvCapabilityGeometryStreams)
         continue;
      if (op(w) == SpvOpDecorate && words(w) >= 3) {
         if (!decorations_written) {
            out = write_decoration(out, tag, SpvDecorationLocation, shader->tag_location);
            out = write_decoration(out, tag, SpvDecorationOffset, 0);
            out = write_decoration(out, tag, SpvDecorationXfbBuffer, 0);
            out = write_decoration(out, tag, SpvDecorationXfbStride, stride);
            decorations_written = true;
         }
         if (w[2] == SpvDecorationStream)
            continue;
         if (words(w) == 4 && (w[2] == SpvDecorationXfbBuffer ||
                               w[2] == SpvDecorationXfbStride || w[2] == SpvDecorationOffset)) {
            uint32_t i = 0;
            while (i < shader->layout.field_count && shader->fields[i] != w[1])
               ++i;
            if (i < shader->layout.field_count) {
               if (shader->layout.fields[i].source_word == UINT32_MAX)
                  continue;
               uint32_t value = 0;
               if (w[2] == SpvDecorationOffset)
                  value = shader->layout.fields[i].source_word * 4;
               if (w[2] == SpvDecorationXfbStride)
                  value = stride;
               out = write_decoration(out, w[1], w[2], value);
               continue;
            }
            if (w[2] != SpvDecorationOffset)
               continue;
         }
      }
      if (op(w) == SpvOpEmitStreamVertex || op(w) == SpvOpEmitVertex) {
         const uint32_t stream = stream_number(shader, w);
         if (selected_stream < STREAM_COUNT && stream != selected_stream)
            continue;
         /* Native single-stream capture consumes every declared field. An
          * output assigned to another stream has no defined captured value.
          */
         for (uint32_t i = 0; i < shader->layout.field_count; ++i) {
            if (shader->layout.fields[i].source_word == UINT32_MAX ||
                shader->layout.buffers[shader->layout.fields[i].buffer].stream == stream)
               continue;
            *out++ = instruction(SpvOpStore, 3);
            *out++ = shader->fields[i];
            *out++ = first_zero + i;
         }
         *out++ = instruction(SpvOpStore, 3);
         *out++ = tag;
         *out++ = first_stream + stream;
         if (rasterizes && stream) {
            /* Capture precedes clipping. A point outside the x plane keeps
             * its record without reaching rasterization.
             */
            uint32_t target = shader->position;
            if (shader->position_member != UINT32_MAX) {
               const uint32_t pointer = shader->position_pointer ? shader->position_pointer :
                  position + POSITION_POINTER;
               target = code[3]++;
               *out++ = instruction(SpvOpAccessChain, 5);
               *out++ = pointer;
               *out++ = target;
               *out++ = shader->position;
               *out++ = position + POSITION_MEMBER;
            }
            *out++ = instruction(SpvOpStore, 3);
            *out++ = target;
            *out++ = position + POSITION_CLIPPED;
         }
         *out++ = instruction(SpvOpEmitVertex, 1);
         continue;
      }
      if (op(w) == SpvOpEndStreamPrimitive || op(w) == SpvOpEndPrimitive) {
         if (selected_stream == STREAM_COUNT || stream_number(shader, w) == selected_stream)
            *out++ = instruction(SpvOpEndPrimitive, 1);
         continue;
      }
      memcpy(out, w, words(w) * sizeof(*out));
      out += words(w);
   }
   return out;
}

static VkResult
lower_point_streams(const VkShaderModuleCreateInfo *original, const char *entry,
                    uint32_t location_limit, uint32_t stride_limit, uint32_t selected_stream,
                    const struct vn_xfb_raster_limits *raster_limits,
                    VkShaderModuleCreateInfo *tagged, struct vn_xfb_stream_layout *layout)
{
   size_t count = original->codeSize / sizeof(uint32_t);
   const uint32_t *code = original->pCode;
   if (!code || original->codeSize % sizeof(uint32_t) || count < 5 ||
       code[0] != SpvMagicNumber)
      return VK_NOT_READY;

   struct point_shader shader = { .code = code, .end = code + count };
   const bool select_stream = selected_stream < STREAM_COUNT;
   if (!parse_shader(&shader, entry) || words(shader.entry) == UINT16_MAX ||
       !layout_outputs(&shader, location_limit, select_stream ? UINT32_MAX : stride_limit) ||
       (raster_limits && !prepare_rasterization(&shader, raster_limits)))
      return VK_NOT_READY;

   if (select_stream) {
      shader.layout.record_words = 1;
      for (uint32_t i = 0; i < shader.layout.field_count; ++i) {
         struct vn_xfb_stream_field *field = &shader.layout.fields[i];
         if (shader.layout.buffers[field->buffer].stream == selected_stream) {
            field->source_word = shader.layout.record_words;
            shader.layout.record_words += field->word_count;
         } else {
            field->source_word = UINT32_MAX;
         }
      }
      if (!(shader.layout.stream_mask & (1u << selected_stream)) ||
          shader.layout.record_words > stride_limit / 4)
         return VK_NOT_READY;
      shader.layout.stream_mask = 1u << selected_stream;
   }

   const bool position_member = raster_limits && shader.position_member != UINT32_MAX;
   const size_t fixed_ids = STREAM_COUNT + 3 + shader.layout.field_count +
                            (raster_limits ? POSITION_ID_COUNT : 0);
   const size_t max_id = 0x3fffff;
   if (code[3] > max_id - fixed_ids ||
       (position_member && shader.emit_count > max_id - fixed_ids - code[3]))
      return VK_NOT_READY;

   const size_t position_words = raster_limits ? 3 * 4 + 7 + (position_member ? 2 * 4 : 0) : 0;
   const size_t extra = 1 + 4 * 4 + 2 * 4 + STREAM_COUNT * 4 + 4 + 3 * shader.layout.field_count + position_words;
   const size_t extra_per_emit = 3 + 3 * shader.layout.field_count +
                                (raster_limits ? 3 : 0) + (position_member ? 5 : 0);
   const size_t max_words = SIZE_MAX / sizeof(uint32_t);
   if (count > max_words - extra || shader.emit_count > (max_words - extra - count) / extra_per_emit)
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   uint32_t *rewritten = malloc((count + extra + shader.emit_count * extra_per_emit) * sizeof(*rewritten));
   if (!rewritten)
      return VK_ERROR_OUT_OF_HOST_MEMORY;

   *tagged = *original;
   tagged->pCode = rewritten;
   tagged->codeSize = (rewrite_shader(&shader, selected_stream, rewritten) - rewritten) * sizeof(*rewritten);
   *layout = shader.layout;
   if (select_stream) {
      layout->field_count = 0;
      for (uint32_t i = 0; i < shader.layout.field_count; ++i) {
         if (shader.layout.fields[i].source_word != UINT32_MAX)
            layout->fields[layout->field_count++] = shader.layout.fields[i];
      }
      for (uint32_t i = 0; i < VN_XFB_STREAM_BUFFER_COUNT; ++i) {
         if (layout->buffers[i].stream != selected_stream)
            layout->buffers[i] = (struct vn_xfb_stream_buffer) { 0 };
      }
   }
   return VK_SUCCESS;
}

VkResult
vn_xfb_lower_point_streams(const VkShaderModuleCreateInfo *original, const char *entry,
                           uint32_t location_limit, uint32_t stride_limit,
                           const struct vn_xfb_raster_limits *raster_limits,
                           VkShaderModuleCreateInfo *tagged, struct vn_xfb_stream_layout *layout)
{
   return lower_point_streams(original, entry, location_limit, stride_limit, STREAM_COUNT, raster_limits,
                              tagged, layout);
}

VkResult
vn_xfb_lower_point_stream(const VkShaderModuleCreateInfo *original, const char *entry,
                          uint32_t location_limit, uint32_t stride_limit, uint32_t stream,
                          VkShaderModuleCreateInfo *packed, struct vn_xfb_stream_layout *layout)
{
   if (stream >= STREAM_COUNT)
      return VK_NOT_READY;
   return lower_point_streams(original, entry, location_limit, stride_limit, stream, NULL, packed, layout);
}

/* SPDX-License-Identifier: MIT */
#include "vn_tess_lower.h"
#include "vn_tess_batch_layout.h"
#include "vn_vertex_replay.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "compiler/spirv/spirv.h"

enum { HEADER_WORDS = 5, MAX_IDS = 1u << 20, UNSET = UINT32_MAX };

struct id_info {
   const uint32_t *declaration;
   uint32_t location, builtin, barrier_semantics, set, binding;
   uint32_t xfb_binding, xfb_offset, xfb_stride;
   uint32_t compute_binding;
   bool patch, block, unsupported_decoration;
};

struct interface {
   uint32_t id, location, elements;
};

struct integer_input {
   uint32_t id, type;
};

struct module {
   const uint32_t *words, *entry;
   size_t count, types, functions, interface_start;
   uint32_t bound, u32, s32, f32, boolean, void_type, void_function;
   uint32_t uv3, fv3, fv4;
   uint32_t domain, spacing, winding, vertices, input_control_points;
   uint32_t primitive_vertices, geometry_invocations;
   struct id_info *ids;
   bool shader_capability;
   struct interface input, control_points, patch, outer, inner, coord;
   struct interface vertex_output;
   const struct vn_vertex_capture_layout *capture;
   struct integer_input vertex_index, instance_index, invocation, primitive, patch_vertices;
   struct interface outputs[VN_TESS_RASTER_VERTEX_VECTORS];
   SpvExecutionModel stage;
   bool point_mode, xfb, geometry_patch_id, input_ftz;
};

struct writer {
   uint32_t *words;
   size_t count, capacity;
   bool failed;
};

struct lowering {
   struct module *module;
   uint32_t next, constants[VN_TESS_FACTOR_WORDS + 1];
   uint32_t entry, group, lane, data, state, arguments, first_vertex, push_u32;
   uint32_t vec_buffer, word_buffer, private_f32, private_fv3, private_fv4;
   uint32_t workgroup_f32, workgroup_fv4;
   struct writer annotations, declarations, *body;
};

static uint32_t
op(const uint32_t *w)
{
   return w[0] & SpvOpCodeMask;
}

static uint32_t
length(const uint32_t *w)
{
   return w[0] >> SpvWordCountShift;
}

static void
append(struct writer *w, uint32_t count, const uint32_t *words)
{
   if (count > w->capacity - w->count) {
      w->failed = true;
      return;
   }
   memcpy(w->words + w->count, words, count * sizeof(*words));
   w->count += count;
}

static void
emit(struct writer *w, SpvOp opcode, uint32_t count, const uint32_t *operands)
{
   const uint32_t header = ((count + 1) << SpvWordCountShift) | opcode;
   append(w, 1, &header);
   if (count)
      append(w, count, operands);
}

#define EMIT(w, opcode, ...) \
   emit((w), (opcode), sizeof((uint32_t[]){ __VA_ARGS__ }) / sizeof(uint32_t), (uint32_t[]){ __VA_ARGS__ })

static uint32_t
result(struct lowering *l, SpvOp opcode, uint32_t type, uint32_t count, const uint32_t *operands)
{
   const uint32_t id = l->next++;
   const uint32_t header[] = { ((count + 3) << SpvWordCountShift) | opcode, type, id };
   append(l->body, 3, header);
   append(l->body, count, operands);
   return id;
}

#define RESULT(l, opcode, type, ...) \
   result((l), (opcode), (type), sizeof((uint32_t[]){ __VA_ARGS__ }) / sizeof(uint32_t), (uint32_t[]){ __VA_ARGS__ })

static const uint32_t *
def(const struct module *m, uint32_t id, SpvOp code)
{
   const uint32_t *d = id && id < m->bound ? m->ids[id].declaration : NULL;
   return d && op(d) == code ? d : NULL;
}

static uint32_t
array_size(const struct module *m, uint32_t type, uint32_t *element)
{
   const uint32_t *a = def(m, type, SpvOpTypeArray);
   const uint32_t *c = a ? def(m, a[3], SpvOpConstant) : NULL;
   if (!c || length(c) != 4 || c[1] != m->u32)
      return 0;
   *element = a[2];
   return c[3];
}

static bool
set_interface(struct interface *out, uint32_t id, uint32_t location, uint32_t elements)
{
   if (out->id)
      return false;
   *out = (struct interface){ id, location, elements };
   return true;
}

static bool
captured_input(const struct module *m, uint32_t id, uint32_t type)
{
   const uint32_t *vector = def(m, type, SpvOpTypeVector);
   const uint32_t scalar = vector ? vector[2] : type;
   const uint32_t width = vector ? vector[3] : 1;
   if (scalar != m->f32 && scalar != m->s32 && scalar != m->u32)
      return false;
   for (uint32_t i = 0; i < m->capture->count; i++) {
      const struct vn_vertex_capture_input *input = &m->capture->inputs[i];
      if (input->id == id)
         return width == input->width && width >= 1 && width <= 4;
   }
   return false;
}

static bool
add_vertex_io(struct module *m, uint32_t id, uint32_t type, bool output)
{
   const struct id_info *info = &m->ids[id];
   if (info->patch || info->xfb_binding != UNSET || info->xfb_offset != UNSET ||
       info->xfb_stride != UNSET)
      return false;
   if (info->builtin == UNSET) {
      if (!output && m->capture)
         return info->location != UNSET && captured_input(m, id, type);
      return info->location == 0 && type == m->fv3 &&
             set_interface(output ? &m->vertex_output : &m->input, id, 0, 1);
   }
   if (output || info->location != UNSET || (type != m->u32 && type != m->s32))
      return false;

   struct integer_input *index;
   switch (info->builtin) {
   case SpvBuiltInVertexIndex: index = &m->vertex_index; break;
   case SpvBuiltInInstanceIndex: index = &m->instance_index; break;
   default: return false;
   }
   if (index->id)
      return false;
   *index = (struct integer_input){ id, type };
   return true;
}

static bool
add_io(struct module *m, uint32_t id, const uint32_t *v)
{
   const uint32_t *ptr = def(m, v[1], SpvOpTypePointer);
   if (length(v) != 4 || !ptr || ptr[2] != v[3] || m->ids[id].unsupported_decoration)
      return false;
   const uint32_t type = ptr[3];
   const struct id_info *i = &m->ids[id];
   const bool output = v[3] == SpvStorageClassOutput;
   if (m->stage == SpvExecutionModelVertex)
      return add_vertex_io(m, id, type, output);
   const bool control = m->stage == SpvExecutionModelTessellationControl;
   const uint32_t builtin = i->builtin;
   uint32_t element = 0, inner_element = 0;
   if (builtin != UNSET && i->location != UNSET)
      return false;
   struct integer_input *integer = NULL;
   if (control && !output && builtin == SpvBuiltInInvocationId)
      integer = &m->invocation;
   if (!output && builtin == SpvBuiltInPrimitiveId)
      integer = &m->primitive;
   if (!output && builtin == SpvBuiltInPatchVertices)
      integer = &m->patch_vertices;
   if (integer) {
      if (integer->id || (type != m->u32 && type != m->s32))
         return false;
      *integer = (struct integer_input){ id, type };
      return true;
   }
   if (!control && !output && builtin == SpvBuiltInTessCoord)
      return type == m->fv3 && set_interface(&m->coord, id, 0, 1);
   if (!control && output && builtin == SpvBuiltInPosition)
      return type == m->fv4 && set_interface(&m->outputs[VN_TESS_RASTER_POSITION], id, 0, 1);
   if (output == control && (builtin == SpvBuiltInTessLevelOuter || builtin == SpvBuiltInTessLevelInner)) {
      const uint32_t size = array_size(m, type, &element);
      return element == m->f32 && size == (builtin == SpvBuiltInTessLevelOuter ? 4 : 2) &&
             set_interface(builtin == SpvBuiltInTessLevelOuter ? &m->outer : &m->inner, id, 0, size);
   }
   if (builtin != UNSET || i->location == UNSET)
      return false;
   if (control && !output) {
      const uint32_t n = array_size(m, type, &element);
      return !i->patch && i->location == 0 && n && n <= VN_TESS_MAX_CONTROL_POINTS &&
             element == m->fv3 && set_interface(&m->input, id, 0, n);
   }
   if (!control && output) {
      if (type != m->fv4 || i->patch || i->location > 1)
         return false;
      const uint32_t slot = i->location == 0 ? VN_TESS_RASTER_LOCATION_0 : VN_TESS_RASTER_COLOR;
      return set_interface(&m->outputs[slot], id, i->location, 1);
   }
   const uint32_t n = array_size(m, type, &element);
   if (i->patch)
      return n && n <= VN_TESS_MAX_PATCH_VALUES && element == m->fv4 && set_interface(&m->patch, id, i->location, n);
   return n && n <= VN_TESS_MAX_CONTROL_POINTS && array_size(m, element, &inner_element) == 1 &&
          inner_element == m->fv4 &&
          set_interface(&m->control_points, id, i->location, n);
}

static bool
float_mode(SpvExecutionMode mode)
{
   return mode == SpvExecutionModeDenormPreserve || mode == SpvExecutionModeDenormFlushToZero ||
          mode == SpvExecutionModeSignedZeroInfNanPreserve || mode == SpvExecutionModeRoundingModeRTE ||
          mode == SpvExecutionModeRoundingModeRTZ;
}

static bool
set_mode(uint32_t *value, uint32_t mode)
{
   if (*value != UNSET && *value != mode)
      return false;
   *value = mode;
   return true;
}

static bool
read_mode(struct module *m, const uint32_t *w)
{
   if (length(w) < 3 || !m->entry || w[1] != m->entry[2])
      return false;
   if (m->stage == SpvExecutionModelVertex) {
      if (length(w) != 4 || !float_mode(w[2]) || w[3] != 32)
         return false;
      m->input_ftz |= w[2] == SpvExecutionModeDenormFlushToZero;
      return true;
   }
   switch (w[2]) {
   case SpvExecutionModeTriangles: return length(w) == 3 && set_mode(&m->domain, VN_TESS_TRIANGLE);
   case SpvExecutionModeQuads: return length(w) == 3 && set_mode(&m->domain, VN_TESS_QUAD);
   case SpvExecutionModeIsolines: return length(w) == 3 && set_mode(&m->domain, VN_TESS_ISOLINE);
   case SpvExecutionModeSpacingEqual: return length(w) == 3 && set_mode(&m->spacing, VN_TESS_INTEGER);
   case SpvExecutionModeSpacingFractionalOdd: return length(w) == 3 && set_mode(&m->spacing, VN_TESS_FRACTIONAL_ODD);
   case SpvExecutionModeSpacingFractionalEven: return length(w) == 3 && set_mode(&m->spacing, VN_TESS_FRACTIONAL_EVEN);
   case SpvExecutionModeVertexOrderCw: return length(w) == 3 && set_mode(&m->winding, 0);
   case SpvExecutionModeVertexOrderCcw: return length(w) == 3 && set_mode(&m->winding, VN_TESS_FLIP_WINDING);
   case SpvExecutionModeOutputVertices: return length(w) == 4 && set_mode(&m->vertices, w[3]);
   case SpvExecutionModePointMode: m->point_mode = true; return length(w) == 3;
   case SpvExecutionModeXfb: m->xfb = true; return m->stage == SpvExecutionModelTessellationEvaluation && length(w) == 3;
   default: return length(w) == 4 && float_mode(w[2]);
   }
}

static bool
read_decoration(struct module *m, const uint32_t *w)
{
   if (length(w) < 3 || !w[1] || w[1] >= m->bound)
      return false;
   struct id_info *info = &m->ids[w[1]];
   switch (w[2]) {
   case SpvDecorationXfbBuffer: return length(w) == 4 && set_mode(&info->xfb_binding, w[3]);
   case SpvDecorationXfbStride: return length(w) == 4 && set_mode(&info->xfb_stride, w[3]);
   case SpvDecorationOffset: return length(w) == 4 && set_mode(&info->xfb_offset, w[3]);
   case SpvDecorationDescriptorSet: return length(w) == 4 && set_mode(&info->set, w[3]);
   case SpvDecorationBinding: return length(w) == 4 && set_mode(&info->binding, w[3]);
   case SpvDecorationBlock: info->block = true; return length(w) == 3;
   case SpvDecorationBuiltIn: return length(w) == 4 && set_mode(&info->builtin, w[3]);
   case SpvDecorationLocation: return length(w) == 4 && set_mode(&info->location, w[3]);
   case SpvDecorationPatch: info->patch = true; return length(w) == 3;
   case SpvDecorationInvariant:
   case SpvDecorationRelaxedPrecision:
      return length(w) == 3;
   default: info->unsupported_decoration = true; return true;
   }
}

static bool
read_entry(struct module *m, const uint32_t *w, const char *name)
{
   if (m->entry || length(w) < 4 || !w[2] || w[2] >= m->bound ||
       w[1] != m->stage)
      return false;
   const char *spv_name = (const char *)(w + 3);
   const char *end = memchr(spv_name, 0, (length(w) - 3) * sizeof(*w));
   if (!end || strcmp(spv_name, name))
      return false;
   m->entry = w;
   m->interface_start = 4 + (end - spv_name) / sizeof(*w);
   return true;
}

static bool
vertex_capability(SpvCapability capability)
{
   switch (capability) {
   case SpvCapabilityShader:
   case SpvCapabilityVulkanMemoryModel:
   case SpvCapabilityDenormPreserve:
   case SpvCapabilityDenormFlushToZero:
   case SpvCapabilitySignedZeroInfNanPreserve:
   case SpvCapabilityRoundingModeRTE:
   case SpvCapabilityRoundingModeRTZ:
   /* DXVK declares these even on the plain vertex-to-control interface. */
   case SpvCapabilityImageQuery:
   case SpvCapabilityClipDistance:
   case SpvCapabilityCullDistance:
   case SpvCapabilityDrawParameters:
      return true;
   default:
      return false;
   }
}

static bool
instruction_string(const uint32_t *w, uint32_t start, const char *value)
{
   const size_t bytes = strlen(value) + 1;
   return length(w) > start && bytes <= (length(w) - start) * sizeof(*w) &&
          !memcmp(w + start, value, bytes);
}

static bool
index_module(struct module *m, const char *name)
{
   const bool vertex = m->stage == SpvExecutionModelVertex;
   bool memory_model = false;
   for (size_t offset = HEADER_WORDS; offset < m->count;) {
      const uint32_t *w = m->words + offset;
      const uint32_t len = length(w), opcode = op(w);
      if (!len || len > m->count - offset)
         return false;
      if (opcode == SpvOpFunction) {
         m->functions = offset;
         break;
      }
      if (!m->types && opcode >= SpvOpTypeVoid && opcode <= SpvOpTypeForwardPointer)
         m->types = offset;
      uint32_t id = 0;
      switch (opcode) {
      case SpvOpCapability:
         if (len != 2 || (vertex && !vertex_capability(w[1])))
            return false;
         m->shader_capability |= w[1] == SpvCapabilityShader;
         break;
      case SpvOpExtension:
         if (vertex && !instruction_string(w, 1, "SPV_KHR_vulkan_memory_model") &&
             !instruction_string(w, 1, "SPV_KHR_float_controls") &&
             !instruction_string(w, 1, "SPV_KHR_shader_draw_parameters"))
            return false;
         break;
      case SpvOpExtInstImport:
         if (vertex && !instruction_string(w, 2, "GLSL.std.450"))
            return false;
         break;
      case SpvOpEntryPoint: if (!read_entry(m, w, name)) return false; break;
      case SpvOpExecutionMode: if (!read_mode(m, w)) return false; break;
      case SpvOpExecutionModeId:
      case SpvOpGroupDecorate:
      case SpvOpGroupMemberDecorate:
      case SpvOpDecorateId:
         return false;
      case SpvOpDecorate: if (!read_decoration(m, w)) return false; break;
      case SpvOpMemoryModel:
         memory_model = len == 3 && w[1] == SpvAddressingModelLogical &&
                        (w[2] == SpvMemoryModelVulkan || (vertex && w[2] == SpvMemoryModelGLSL450));
         break;
      case SpvOpTypeVoid: if (len != 2) return false; id = m->void_type = w[1]; break;
      case SpvOpTypeBool: if (len != 2) return false; id = m->boolean = w[1]; break;
      case SpvOpTypeInt:
         if (len != 4) return false;
         id = w[1];
         if (w[2] == 32 && w[3] == 0) m->u32 = id;
         if (w[2] == 32 && w[3] == 1) m->s32 = id;
         break;
      case SpvOpTypeFloat:
         if (len != 3) return false;
         id = w[1];
         if (w[2] == 32) m->f32 = id;
         break;
      case SpvOpTypeVector:
         if (len != 4) return false;
         id = w[1];
         if (w[2] == m->u32 && w[3] == 3) m->uv3 = id;
         if (w[2] == m->f32 && w[3] == 3) m->fv3 = id;
         if (w[2] == m->f32 && w[3] == 4) m->fv4 = id;
         break;
      case SpvOpTypeFunction:
         if (len < 3) return false;
         id = w[1];
         if (len == 3 && w[2] == m->void_type) m->void_function = id;
         break;
      case SpvOpTypeStruct:
         if (len < 2) return false;
         id = w[1];
         break;
      case SpvOpTypePointer:
      case SpvOpTypeArray:
         if (len != 4) return false;
         id = w[1];
         break;
      case SpvOpConstant:
         if (len < 4) return false;
         id = w[2];
         break;
      case SpvOpVariable:
         if (len < 4 || (w[3] != SpvStorageClassPrivate && w[3] != SpvStorageClassInput &&
                         w[3] != SpvStorageClassOutput && w[3] != SpvStorageClassUniform))
            return false;
         id = w[2];
         break;
      default: break;
      }
      if (id) {
         if (id >= m->bound || m->ids[id].declaration)
            return false;
         m->ids[id].declaration = w;
      }
      offset += len;
   }
   if (!memory_model || !m->entry || !m->functions || !m->types || !m->f32 ||
       !m->void_type || !m->void_function || !m->fv3 || (!vertex && (!m->u32 || !m->fv4)))
      return false;
   for (uint32_t id = 1; id < m->bound; id++) {
      const uint32_t *v = def(m, id, SpvOpVariable);
      if (v && (v[3] == SpvStorageClassInput || v[3] == SpvStorageClassOutput) && !add_io(m, id, v))
         return false;
   }
   if (vertex)
      return m->vertex_output.id != 0;
   return m->control_points.id && (m->stage == SpvExecutionModelTessellationControl ?
                                  m->input.id && m->invocation.id && m->outer.id :
                                  m->outputs[VN_TESS_RASTER_POSITION].id && m->outputs[VN_TESS_RASTER_COLOR].id && m->coord.id);
}

static VkResult
read_module(const VkShaderModuleCreateInfo *src, const char *entry, SpvExecutionModel stage,
             const struct vn_vertex_capture_layout *capture, struct module *m)
{
   if (!src->pCode || src->codeSize % sizeof(uint32_t) || src->codeSize < HEADER_WORDS * sizeof(uint32_t) ||
       src->pCode[0] != SpvMagicNumber || src->pCode[1] < 0x00010400 || !src->pCode[3] || src->pCode[3] > MAX_IDS)
      return VK_ERROR_FEATURE_NOT_PRESENT;
   *m = (struct module){ .words = src->pCode, .count = src->codeSize / sizeof(uint32_t), .bound = src->pCode[3],
                         .domain = UNSET, .spacing = UNSET, .winding = UNSET, .vertices = UNSET, .stage = stage, .capture = capture };
   m->ids = calloc(m->bound, sizeof(*m->ids));
   if (!m->ids)
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   for (uint32_t id = 0; id < m->bound; id++) {
      m->ids[id].builtin = m->ids[id].location = m->ids[id].set = m->ids[id].binding = UNSET;
      m->ids[id].xfb_binding = m->ids[id].xfb_offset = m->ids[id].xfb_stride = UNSET;
   }
   return index_module(m, entry) ? VK_SUCCESS : VK_ERROR_FEATURE_NOT_PRESENT;
}

static bool
map_uniforms(struct module *m, struct vn_tess_lowered *lowered)
{
   for (uint32_t id = 1; id < m->bound; id++) {
      struct id_info *info = &m->ids[id];
      const uint32_t *v = def(m, id, SpvOpVariable);
      if (!v || v[3] != SpvStorageClassUniform) {
         if (info->set != UNSET || info->binding != UNSET)
            return false;
         continue;
      }
      const uint32_t *ptr = def(m, v[1], SpvOpTypePointer);
      if (length(v) != 4 || !ptr || ptr[2] != SpvStorageClassUniform ||
          !def(m, ptr[3], SpvOpTypeStruct) || !m->ids[ptr[3]].block ||
          info->set == UNSET || info->binding == UNSET || info->unsupported_decoration)
         return false;

      uint32_t slot = 0;
      while (slot < lowered->uniform_count && (lowered->uniforms[slot].set != info->set ||
             lowered->uniforms[slot].binding != info->binding))
         slot++;
      if (slot == lowered->uniform_count) {
         if (slot == VN_TESS_MAX_UNIFORMS)
            return false;
         lowered->uniforms[slot] = (struct vn_tess_uniform){ info->set, info->binding };
         lowered->uniform_count++;
      }
      info->compute_binding = VN_TESS_SCRATCH_BINDINGS + slot;
   }
   return true;
}

static bool
map_xfb(const struct module *m, struct vn_tess_lowered *lowered)
{
   if (!m->xfb)
      return true;
   bool captured = false;
   for (uint32_t slot = 0; slot < VN_TESS_RASTER_VERTEX_VECTORS; slot++) {
      const uint32_t id = m->outputs[slot].id;
      const struct id_info *info = &m->ids[id];
      if (!id || info->xfb_offset == UNSET)
         continue;
      if (info->xfb_binding == UNSET || info->xfb_stride == UNSET || info->xfb_stride % 4 ||
          info->xfb_offset % 4 || info->xfb_offset > info->xfb_stride ||
          info->xfb_stride - info->xfb_offset < sizeof(float[4]))
         return false;
      lowered->xfb[slot] = (struct vn_tess_xfb_field){ info->xfb_binding, info->xfb_offset, info->xfb_stride };
      captured = true;
   }
   return captured;
}

static SpvStorageClass
storage(const struct module *m, SpvStorageClass source)
{
   if (source == SpvStorageClassOutput)
      return m->stage == SpvExecutionModelTessellationControl ? SpvStorageClassWorkgroup : SpvStorageClassPrivate;
   return source == SpvStorageClassInput ? SpvStorageClassPrivate : source;
}

static uint32_t
get_pointer_type(struct lowering *l, SpvStorageClass category, uint32_t type)
{
   const struct module *m = l->module;
   for (uint32_t i = 1; i < m->bound; i++) {
      const uint32_t *p = def(m, i, SpvOpTypePointer);
      if (p && storage(m, p[2]) == category && p[3] == type)
         return i;
   }
   const uint32_t id = l->next++;
   EMIT(&l->declarations, SpvOpTypePointer, id, category, type);
   return id;
}

static uint32_t
constant(struct lowering *l, uint32_t type, uint32_t value)
{
   const uint32_t id = l->next++;
   EMIT(&l->declarations, SpvOpConstant, type, id, value);
   return id;
}

static uint32_t
storage_buffer(struct lowering *l, uint32_t scalar, uint32_t stride, uint32_t binding, uint32_t *element)
{
   const uint32_t array = l->next++, block = l->next++, block_pointer = l->next++, variable = l->next++;
   EMIT(&l->declarations, SpvOpTypeRuntimeArray, array, scalar);
   EMIT(&l->declarations, SpvOpTypeStruct, block, array);
   EMIT(&l->declarations, SpvOpTypePointer, block_pointer, SpvStorageClassStorageBuffer, block);
   EMIT(&l->declarations, SpvOpVariable, block_pointer, variable, SpvStorageClassStorageBuffer);
   EMIT(&l->annotations, SpvOpDecorate, array, SpvDecorationArrayStride, stride);
   EMIT(&l->annotations, SpvOpDecorate, block, SpvDecorationBlock);
   EMIT(&l->annotations, SpvOpMemberDecorate, block, 0, SpvDecorationOffset, 0);
   EMIT(&l->annotations, SpvOpDecorate, variable, SpvDecorationDescriptorSet, 0);
   EMIT(&l->annotations, SpvOpDecorate, variable, SpvDecorationBinding, binding);
   if (!*element)
      *element = get_pointer_type(l, SpvStorageClassStorageBuffer, scalar);
   return variable;
}

static void
setup_vertex(struct lowering *l)
{
   struct module *m = l->module;
   if (m->vertex_index.id && !m->capture) {
      const uint32_t block = l->next++;
      EMIT(&l->declarations, SpvOpTypeStruct, block, m->u32);
      const uint32_t pointer = get_pointer_type(l, SpvStorageClassPushConstant, block);
      l->push_u32 = get_pointer_type(l, SpvStorageClassPushConstant, m->u32);
      l->first_vertex = l->next++;
      EMIT(&l->declarations, SpvOpVariable, pointer, l->first_vertex, SpvStorageClassPushConstant);
      EMIT(&l->annotations, SpvOpDecorate, block, SpvDecorationBlock);
      EMIT(&l->annotations, SpvOpMemberDecorate, block, 0, SpvDecorationOffset, 0);
   }
}

static void
setup(struct lowering *l)
{
   struct module *m = l->module;
   const bool vertex = m->stage == SpvExecutionModelVertex;
   l->entry = l->next++;
   if (vertex && !m->u32) {
      m->u32 = l->next++;
      EMIT(&l->declarations, SpvOpTypeInt, m->u32, 32, 0);
   }
   if (vertex && !m->fv4) {
      m->fv4 = l->next++;
      EMIT(&l->declarations, SpvOpTypeVector, m->fv4, m->f32, 4);
   }
   if (!m->boolean && (!vertex || m->input_ftz)) {
      m->boolean = l->next++;
      EMIT(&l->declarations, SpvOpTypeBool, m->boolean);
   }
   if (!m->uv3) {
      m->uv3 = l->next++;
      EMIT(&l->declarations, SpvOpTypeVector, m->uv3, m->u32, 3);
   }
   const uint32_t group_ptr = get_pointer_type(l, SpvStorageClassInput, m->uv3);
   const uint32_t lane_ptr = get_pointer_type(l, SpvStorageClassInput, m->u32);
   l->group = l->next++;
   l->lane = l->next++;
   EMIT(&l->declarations, SpvOpVariable, group_ptr, l->group, SpvStorageClassInput);
   EMIT(&l->declarations, SpvOpVariable, lane_ptr, l->lane, SpvStorageClassInput);
   EMIT(&l->annotations, SpvOpDecorate, l->group, SpvDecorationBuiltIn, SpvBuiltInWorkgroupId);
   EMIT(&l->annotations, SpvOpDecorate, l->lane, SpvDecorationBuiltIn, SpvBuiltInLocalInvocationIndex);
   l->data = storage_buffer(l, m->fv4, 16, 0, &l->vec_buffer);
   if (!vertex)
      l->state = storage_buffer(l, m->u32, 4, 1, &l->word_buffer);
   if (vertex || m->primitive.id || m->geometry_patch_id)
      l->arguments = storage_buffer(l, m->u32, 4, 2, &l->word_buffer);
   for (uint32_t i = 0; i < sizeof(l->constants) / sizeof(*l->constants); i++)
      l->constants[i] = constant(l, m->u32, i);
   if (vertex) {
      setup_vertex(l);
      return;
   }
   l->private_fv3 = get_pointer_type(l, SpvStorageClassPrivate, m->fv3);
   if (m->stage == SpvExecutionModelTessellationControl) {
      l->workgroup_f32 = get_pointer_type(l, SpvStorageClassWorkgroup, m->f32);
      l->workgroup_fv4 = get_pointer_type(l, SpvStorageClassWorkgroup, m->fv4);
   } else {
      l->private_f32 = get_pointer_type(l, SpvStorageClassPrivate, m->f32);
      l->private_fv4 = get_pointer_type(l, SpvStorageClassPrivate, m->fv4);
   }
}

static uint32_t
add(struct lowering *l, uint32_t a, uint32_t b)
{
   return RESULT(l, SpvOpIAdd, l->module->u32, a, b);
}

static uint32_t
multiply(struct lowering *l, uint32_t a, uint32_t b)
{
   return RESULT(l, SpvOpIMul, l->module->u32, a, b);
}

static uint32_t
literal(struct lowering *l, uint32_t n)
{
   return n < sizeof(l->constants) / sizeof(*l->constants) ? l->constants[n] : constant(l, l->module->u32, n);
}

static uint32_t
buffer_ptr(struct lowering *l, bool state, uint32_t index)
{
   return RESULT(l, SpvOpAccessChain, state ? l->word_buffer : l->vec_buffer,
                 state ? l->state : l->data, l->constants[0], index);
}

static uint32_t
load(struct lowering *l, uint32_t type, uint32_t ptr)
{
   return RESULT(l, SpvOpLoad, type, ptr);
}

static void
store(struct lowering *l, uint32_t ptr, uint32_t value)
{
   EMIT(l->body, SpvOpStore, ptr, value);
}

static uint32_t
item_ptr(struct lowering *l, uint32_t index, uint32_t stride, uint32_t first)
{
   return add(l, multiply(l, index, literal(l, stride)), literal(l, first));
}

static void
increment(struct lowering *l, uint32_t index, uint32_t value)
{
   RESULT(l, SpvOpAtomicIAdd, l->module->u32, buffer_ptr(l, true, l->constants[index]),
          l->constants[SpvScopeWorkgroup], l->constants[0], value);
}

static uint32_t
factor_bits(struct lowering *l, struct interface factor, uint32_t i)
{
   if (!factor.id || i >= factor.elements)
      return l->constants[0];
   const uint32_t p = RESULT(l, SpvOpAccessChain, l->workgroup_f32, factor.id, l->constants[i]);
   return RESULT(l, SpvOpBitcast, l->module->u32, load(l, l->module->f32, p));
}

static uint32_t
load_argument(struct lowering *l, uint32_t word)
{
   const uint32_t pointer = RESULT(l, SpvOpAccessChain, l->word_buffer,
                                   l->arguments, l->constants[0], word);
   return load(l, l->module->u32, pointer);
}

static uint32_t
patches_per_instance(struct lowering *l)
{
   const uint32_t index_count = load_argument(l, l->constants[0]);
   return RESULT(l, SpvOpUDiv, l->module->u32, index_count, literal(l, l->module->input_control_points));
}

static uint32_t
primitive_id(struct lowering *l, uint32_t patch)
{
   const struct module *m = l->module;
   /* The indirect recorder accepts complete patches with no primitive
    * restart and splits at instance boundaries. PrimitiveId starts at zero
    * for every instance, so it is independent of batch and BaseInstance. */
   return RESULT(l, SpvOpUMod, m->u32, patch, patches_per_instance(l));
}

static void
store_integer_input(struct lowering *l, struct integer_input input, uint32_t value)
{
   if (input.type != l->module->u32)
      value = RESULT(l, SpvOpBitcast, input.type, value);
   store(l, input.id, value);
}

static uint32_t
vertex_component(struct lowering *l, uint32_t word)
{
   const struct module *m = l->module;
   uint32_t bits = load_argument(l, word);
   if (m->input_ftz) {
      const uint32_t exponent = RESULT(l, SpvOpBitwiseAnd, m->u32, bits, literal(l, 0x7f800000));
      const uint32_t denorm = RESULT(l, SpvOpIEqual, m->boolean, exponent, l->constants[0]);
      const uint32_t zero = RESULT(l, SpvOpBitwiseAnd, m->u32, bits, literal(l, 0x80000000));
      bits = RESULT(l, SpvOpSelect, m->u32, denorm, zero, bits);
   }
   return RESULT(l, SpvOpBitcast, m->f32, bits);
}

static void
load_vertex_capture(struct lowering *l, uint32_t patch, uint32_t lane)
{
   const struct module *m = l->module;
   const uint32_t invocation = add(l, multiply(l, patch, literal(l, m->input_control_points)), lane);
   const uint32_t record = item_ptr(l, invocation, m->capture->words_per_record, VN_TESS_CAPTURE_WORD);
   if (m->vertex_index.id)
      store_integer_input(l, m->vertex_index, load_argument(l, record));
   for (uint32_t i = 0; i < m->capture->count; i++) {
      const struct vn_vertex_capture_input *input = &m->capture->inputs[i];
      const uint32_t *var = def(m, input->id, SpvOpVariable);
      const uint32_t type = def(m, var[1], SpvOpTypePointer)[3];
      const uint32_t scalar = input->width == 1 ? type : def(m, type, SpvOpTypeVector)[2];
      uint32_t components[] = { type, l->next++, 0, 0, 0, 0 };
      const uint32_t start = add(l, record, literal(l, input->word));
      for (uint32_t j = 0; j < input->width; j++) {
         const uint32_t word = j ? add(l, start, l->constants[j]) : start;
         if (scalar == m->f32) {
            components[2 + j] = vertex_component(l, word);
         } else {
            const uint32_t bits = load_argument(l, word);
            components[2 + j] = scalar == m->u32 ? bits : RESULT(l, SpvOpBitcast, scalar, bits);
         }
      }
      if (input->width > 1)
         emit(l->body, SpvOpCompositeConstruct, 2 + input->width, components);
      store(l, input->id, input->width == 1 ? components[2] : components[1]);
   }
}

static void
vertex_body(struct lowering *l, uint32_t patch, uint32_t lane)
{
   const struct module *m = l->module;
   const uint32_t width = literal(l, m->input_control_points);
   const uint32_t patches = patches_per_instance(l);
   if (m->instance_index.id) {
      const uint32_t instance = RESULT(l, SpvOpUDiv, m->u32, patch, patches);
      const uint32_t base = load_argument(l, literal(l, offsetof(VkDrawIndexedIndirectCommand, firstInstance) / 4));
      store_integer_input(l, m->instance_index, add(l, instance, base));
   }
   if (m->capture) {
      load_vertex_capture(l, patch, lane);
   } else if (m->input.id || m->vertex_index.id) {
      const uint32_t local_patch = RESULT(l, SpvOpUMod, m->u32, patch, patches);
      const uint32_t first = load_argument(l, literal(l, offsetof(VkDrawIndexedIndirectCommand, firstIndex) / 4));
      const uint32_t index = add(l, add(l, first, multiply(l, local_patch, width)), lane);
      const uint32_t pair = RESULT(l, SpvOpShiftRightLogical, m->u32, index, l->constants[1]);
      const uint32_t packed = load_argument(l, add(l, literal(l, VN_TESS_INPUT_INDEX_WORD), pair));
      const uint32_t high = RESULT(l, SpvOpBitwiseAnd, m->u32, index, l->constants[1]);
      const uint32_t shift = multiply(l, high, literal(l, 16));
      const uint32_t bits = RESULT(l, SpvOpShiftRightLogical, m->u32, packed, shift);
      const uint32_t offset = RESULT(l, SpvOpBitwiseAnd, m->u32, bits, literal(l, UINT16_MAX));
      const uint32_t base = load_argument(l, literal(l, offsetof(VkDrawIndexedIndirectCommand, vertexOffset) / 4));
      const uint32_t vertex = add(l, offset, base);
      if (m->vertex_index.id) {
         /* Direct non-indexed draws stage a window beginning at firstVertex. */
         const uint32_t pointer = RESULT(l, SpvOpAccessChain, l->push_u32,
                                         l->first_vertex, l->constants[0]);
         const uint32_t first_vertex = load(l, m->u32, pointer);
         store_integer_input(l, m->vertex_index, add(l, vertex, first_vertex));
      }
      if (m->input.id) {
         const uint32_t word = item_ptr(l, vertex, 3, VN_TESS_INPUT_VERTEX_WORD);
         const uint32_t x = vertex_component(l, word);
         const uint32_t y = vertex_component(l, add(l, word, l->constants[1]));
         const uint32_t z = vertex_component(l, add(l, word, l->constants[2]));
         store(l, m->input.id, RESULT(l, SpvOpCompositeConstruct, m->fv3, x, y, z));
      }
   }
   RESULT(l, SpvOpFunctionCall, m->void_type, m->entry[2]);
   const uint32_t xyz = load(l, m->fv3, m->vertex_output.id);
   const uint32_t zero = constant(l, m->f32, 0);
   const uint32_t point = RESULT(l, SpvOpCompositeConstruct, m->fv4, xyz, zero);
   store(l, buffer_ptr(l, false, add(l, multiply(l, patch, width), lane)), point);
}

static void
control_body(struct lowering *l, uint32_t patch, uint32_t lane, uint32_t domain, uint32_t flags)
{
   const struct module *m = l->module;
   store_integer_input(l, m->invocation, lane);
   const uint32_t base = multiply(l, patch, literal(l, m->input_control_points));
   for (uint32_t i = 0; i < m->input_control_points; i++) {
      const uint32_t index = literal(l, i);
      const uint32_t value = load(l, m->fv4, buffer_ptr(l, false, add(l, base, index)));
      const uint32_t xyz = RESULT(l, SpvOpVectorShuffle, m->fv3, value, value, 0, 1, 2);
      store(l, RESULT(l, SpvOpAccessChain, l->private_fv3, m->input.id, index), xyz);
   }
   RESULT(l, SpvOpFunctionCall, m->void_type, m->entry[2]);
   uint32_t semantics = SpvMemorySemanticsAcquireReleaseMask | SpvMemorySemanticsWorkgroupMemoryMask |
                        SpvMemorySemanticsMakeAvailableMask | SpvMemorySemanticsMakeVisibleMask;
   EMIT(l->body, SpvOpControlBarrier, l->constants[SpvScopeWorkgroup], l->constants[SpvScopeWorkgroup], literal(l, semantics));
   const uint32_t hull = item_ptr(l, patch, VN_TESS_HULL_STRIDE, VN_TESS_HULL_START);
   const uint32_t point_ptr = RESULT(l, SpvOpAccessChain, l->workgroup_fv4, m->control_points.id, lane, l->constants[0]);
   store(l, buffer_ptr(l, false, add(l, hull, lane)), load(l, m->fv4, point_ptr));
   const uint32_t leader = RESULT(l, SpvOpIEqual, m->boolean, lane, l->constants[0]);
   const uint32_t write = l->next++, done = l->next++;
   EMIT(l->body, SpvOpSelectionMerge, done, SpvSelectionControlMaskNone);
   EMIT(l->body, SpvOpBranchConditional, leader, write, done);
   EMIT(l->body, SpvOpLabel, write);
   for (uint32_t i = 0; i < m->patch.elements; i++) {
      const uint32_t p = RESULT(l, SpvOpAccessChain, l->workgroup_fv4, m->patch.id, literal(l, i));
      store(l, buffer_ptr(l, false, add(l, hull, literal(l, VN_TESS_MAX_CONTROL_POINTS + i))), load(l, m->fv4, p));
   }
   const uint32_t factor = item_ptr(l, patch, VN_TESS_FACTOR_WORDS, VN_TESS_STATE_FACTORS);
   for (uint32_t i = 0; i < 4; i++)
      store(l, buffer_ptr(l, true, add(l, factor, l->constants[i])), factor_bits(l, m->outer, i));
   for (uint32_t i = 0; i < 2; i++)
      store(l, buffer_ptr(l, true, add(l, factor, l->constants[4 + i])), factor_bits(l, m->inner, i));
   store(l, buffer_ptr(l, true, add(l, factor, l->constants[6])), literal(l, domain));
   store(l, buffer_ptr(l, true, add(l, factor, l->constants[7])), literal(l, flags));
   increment(l, 0, l->constants[1]);
   EMIT(l->body, SpvOpBranch, done);
   EMIT(l->body, SpvOpLabel, done);
}

static void
load_tess_levels(struct lowering *l, uint32_t factors, struct interface levels, uint32_t offset)
{
   const struct module *m = l->module;
   for (uint32_t i = 0; i < levels.elements; i++) {
      const uint32_t bits = load(l, m->u32, buffer_ptr(l, true, add(l, factors, l->constants[offset + i])));
      const uint32_t dst = RESULT(l, SpvOpAccessChain, l->private_f32, levels.id, l->constants[i]);
      store(l, dst, RESULT(l, SpvOpBitcast, m->f32, bits));
   }
}

static void
evaluation_body(struct lowering *l, uint32_t patch, uint32_t lane, uint32_t domain, uint32_t id)
{
   const struct module *m = l->module;
   const uint32_t counts = item_ptr(l, patch, 2, VN_TESS_STATE_COUNTS);
   const uint32_t point_count = load(l, m->u32, buffer_ptr(l, true, counts));
   const uint32_t index_count = load(l, m->u32, buffer_ptr(l, true, add(l, counts, l->constants[1])));
   const uint32_t points_fit = RESULT(l, SpvOpULessThanEqual, m->boolean, point_count, literal(l, VN_TESS_MAX_DOMAIN_POINTS));
   const uint32_t indices_fit = RESULT(l, SpvOpULessThanEqual, m->boolean, index_count, literal(l, VN_TESS_MAX_DOMAIN_INDICES));
   const uint32_t fits = RESULT(l, SpvOpLogicalAnd, m->boolean, points_fit, indices_fit);
   const uint32_t base = multiply(l, patch, literal(l, VN_TESS_MAX_DOMAIN_POINTS));
   const uint32_t leader = RESULT(l, SpvOpIEqual, m->boolean, lane, l->constants[0]);
   const uint32_t write = l->next++, prepared = l->next++;
   EMIT(l->body, SpvOpSelectionMerge, prepared, SpvSelectionControlMaskNone);
   EMIT(l->body, SpvOpBranchConditional, leader, write, prepared);
   EMIT(l->body, SpvOpLabel, write);
   const uint32_t draw = item_ptr(l, patch, VN_TESS_DRAW_WORDS, VN_TESS_STATE_DRAW_START);
   const uint32_t args[] = {
      RESULT(l, SpvOpSelect, m->u32, fits, index_count, l->constants[0]), l->constants[1],
      multiply(l, patch, literal(l, VN_TESS_MAX_DOMAIN_INDICES)), base,
      m->geometry_patch_id ? id : l->constants[0],
   };
   for (uint32_t i = 0; i < VN_TESS_DRAW_WORDS; i++)
      store(l, buffer_ptr(l, true, add(l, draw, l->constants[i])), args[i]);
   if (m->geometry_invocations || m->xfb) {
      const uint32_t primitives = RESULT(l, SpvOpUDiv, m->u32, args[0], literal(l, m->primitive_vertices));
      if (m->geometry_invocations)
         increment(l, VN_TESS_STATE_GS_INVOCATIONS, multiply(l, primitives, literal(l, m->geometry_invocations)));
      else
         increment(l, VN_TESS_STATE_DOMAIN_PRIMITIVES, primitives);
   }
   increment(l, 2, RESULT(l, SpvOpSelect, m->u32, fits, l->constants[0], l->constants[1]));
   EMIT(l->body, SpvOpBranch, prepared);
   EMIT(l->body, SpvOpLabel, prepared);
   const uint32_t head = l->next++, loop = l->next++, body = l->next++, next = l->next++, end = l->next++;
   const uint32_t done = l->next++, vertex = l->next++, advanced = l->next++;
   const uint32_t nonempty = RESULT(l, SpvOpINotEqual, m->boolean, point_count, l->constants[0]);
   const uint32_t active = RESULT(l, SpvOpLogicalAnd, m->boolean, fits, nonempty);
   EMIT(l->body, SpvOpSelectionMerge, done, SpvSelectionControlMaskNone);
   EMIT(l->body, SpvOpBranchConditional, active, head, done);
   EMIT(l->body, SpvOpLabel, head);
   const uint32_t hull = item_ptr(l, patch, VN_TESS_HULL_STRIDE, VN_TESS_HULL_START);
   for (uint32_t i = 0; i < m->vertices; i++) {
      const uint32_t index = literal(l, i);
      const uint32_t p = RESULT(l, SpvOpAccessChain, l->private_fv4, m->control_points.id, index, l->constants[0]);
      store(l, p, load(l, m->fv4, buffer_ptr(l, false, add(l, hull, index))));
   }
   for (uint32_t i = 0; i < m->patch.elements; i++) {
      const uint32_t p = RESULT(l, SpvOpAccessChain, l->private_fv4, m->patch.id, literal(l, i));
      store(l, p, load(l, m->fv4, buffer_ptr(l, false, add(l, hull, literal(l, VN_TESS_MAX_CONTROL_POINTS + i)))));
   }
   const uint32_t factors = item_ptr(l, patch, VN_TESS_FACTOR_WORDS, VN_TESS_STATE_FACTORS);
   load_tess_levels(l, factors, m->outer, 0);
   load_tess_levels(l, factors, m->inner, 4);
   EMIT(l->body, SpvOpBranch, loop);
   EMIT(l->body, SpvOpLabel, loop);
   EMIT(l->body, SpvOpPhi, m->u32, vertex, lane, head, advanced, next);
   const uint32_t in_range = RESULT(l, SpvOpULessThan, m->boolean, vertex, point_count);
   EMIT(l->body, SpvOpLoopMerge, end, next, SpvLoopControlMaskNone);
   EMIT(l->body, SpvOpBranchConditional, in_range, body, end);
   EMIT(l->body, SpvOpLabel, body);
   const uint32_t global_point = add(l, base, vertex);
   const uint32_t point = item_ptr(l, global_point, 2, VN_TESS_STATE_POINTS);
   const uint32_t scale = constant(l, m->f32, 0x37800000); /* 2^-16 */
   uint32_t uvw[3];
   for (uint32_t i = 0; i < 2; i++) {
      const uint32_t fixed = load(l, m->u32, buffer_ptr(l, true, add(l, point, l->constants[i])));
      const uint32_t value = RESULT(l, SpvOpConvertUToF, m->f32, fixed);
      uvw[i] = RESULT(l, SpvOpFMul, m->f32, value, scale);
   }
   uvw[2] = constant(l, m->f32, 0);
   if (domain == VN_TESS_TRIANGLE) {
      const uint32_t one = constant(l, m->f32, 0x3f800000);
      const uint32_t rem = RESULT(l, SpvOpFSub, m->f32, one, uvw[0]);
      uvw[2] = RESULT(l, SpvOpFSub, m->f32, rem, uvw[1]);
   }
   store(l, m->coord.id, RESULT(l, SpvOpCompositeConstruct, m->fv3, uvw[0], uvw[1], uvw[2]));
   RESULT(l, SpvOpFunctionCall, m->void_type, m->entry[2]);
   const uint32_t raster = item_ptr(l, global_point, VN_TESS_RASTER_VERTEX_VECTORS, VN_TESS_RASTER_START);
   for (uint32_t slot = 0; slot < VN_TESS_RASTER_VERTEX_VECTORS; slot++) {
      if (m->outputs[slot].id)
         store(l, buffer_ptr(l, false, add(l, raster, l->constants[slot])),
               load(l, m->fv4, m->outputs[slot].id));
   }
   increment(l, 1, l->constants[1]);
   EMIT(l->body, SpvOpBranch, next);
   EMIT(l->body, SpvOpLabel, next);
   EMIT(l->body, SpvOpIAdd, m->u32, advanced, vertex, literal(l, VN_TESS_DOMAIN_WORKGROUP_SIZE));
   EMIT(l->body, SpvOpBranch, loop);
   EMIT(l->body, SpvOpLabel, end);
   EMIT(l->body, SpvOpBranch, done);
   EMIT(l->body, SpvOpLabel, done);
}

static bool
prepare_barriers(struct lowering *l)
{
   struct module *m = l->module;
   for (size_t i = m->functions; i < m->count;) {
      const uint32_t *w = m->words + i;
      if (!length(w) || length(w) > m->count - i)
         return false;
      if (op(w) == SpvOpControlBarrier || op(w) == SpvOpMemoryBarrier) {
         if (m->stage == SpvExecutionModelVertex)
            return false;
         const uint32_t index = op(w) == SpvOpControlBarrier ? 3 : 2;
         const uint32_t *semantics = length(w) == index + 1 ? def(m, w[index], SpvOpConstant) : NULL;
         if (!semantics || length(semantics) != 4 || semantics[1] != m->u32)
            return false;
         if (semantics[3] & SpvMemorySemanticsOutputMemoryMask) {
            if (m->stage != SpvExecutionModelTessellationControl)
               return false;
            if (!m->ids[w[index]].barrier_semantics) {
               const uint32_t bits = (semantics[3] & ~SpvMemorySemanticsOutputMemoryMask) | SpvMemorySemanticsWorkgroupMemoryMask;
               m->ids[w[index]].barrier_semantics = constant(l, m->u32, bits);
            }
         }
      }
      i += length(w);
   }
   return true;
}

static void
write_entry(struct writer *out, const struct lowering *l)
{
   const struct module *m = l->module;
   const uint32_t vars = length(m->entry) - m->interface_start;
   uint32_t internal[] = { l->group, l->lane, l->data, 0, 0 };
   uint32_t internal_count = 3;
   if (l->state)
      internal[internal_count++] = l->state;
   if (l->arguments)
      internal[internal_count++] = l->arguments;
   if (l->first_vertex)
      internal[internal_count++] = l->first_vertex;
   const uint32_t header[] = {
      ((5 + vars + internal_count) << SpvWordCountShift) | SpvOpEntryPoint,
      SpvExecutionModelGLCompute, l->entry, 0x6e69616d, 0,  /* main */
   };
   append(out, 5, header);
   append(out, vars, m->entry + m->interface_start);
   append(out, internal_count, internal);
   const uint32_t group_size = m->stage == SpvExecutionModelTessellationEvaluation ?
      VN_TESS_DOMAIN_WORKGROUP_SIZE : m->stage == SpvExecutionModelTessellationControl ?
      m->vertices : m->input_control_points;
   EMIT(out, SpvOpExecutionMode, l->entry, SpvExecutionModeLocalSize, group_size, 1, 1);
}

static void
copy_module(struct writer *out, const struct lowering *l)
{
   const struct module *m = l->module;
   if (!m->shader_capability)
      EMIT(out, SpvOpCapability, SpvCapabilityShader);
   for (size_t i = HEADER_WORDS; i < m->count; i += length(m->words + i)) {
      const uint32_t *w = m->words + i;
      if (i == m->types)
         append(out, l->annotations.count, l->annotations.words);
      if (i == m->functions)
         append(out, l->declarations.count, l->declarations.words);
      switch (op(w)) {
      case SpvOpCapability:
         if (w[1] == SpvCapabilityTessellation || w[1] == SpvCapabilityClipDistance || w[1] == SpvCapabilityCullDistance ||
             w[1] == SpvCapabilityTransformFeedback)
            continue;
         break;
      case SpvOpEntryPoint:
         write_entry(out, l);
         continue;
      case SpvOpExecutionMode:
         if (float_mode(w[2]))
            EMIT(out, SpvOpExecutionMode, l->entry, w[2], w[3]);
         continue;
      case SpvOpDecorate: {
         const uint32_t *v = def(m, w[1], SpvOpVariable);
         if (w[2] == SpvDecorationDescriptorSet || w[2] == SpvDecorationBinding) {
            EMIT(out, SpvOpDecorate, w[1], w[2], w[2] == SpvDecorationDescriptorSet ? 0 : m->ids[w[1]].compute_binding);
            continue;
         }
         if (v && (v[3] == SpvStorageClassInput || v[3] == SpvStorageClassOutput) && w[2] != SpvDecorationRelaxedPrecision)
            continue;
         break;
      }
      case SpvOpTypePointer:
         EMIT(out, SpvOpTypePointer, w[1], storage(m, w[2]), w[3]);
         continue;
      case SpvOpVariable:
         if (w[3] == SpvStorageClassInput || w[3] == SpvStorageClassOutput) {
            EMIT(out, SpvOpVariable, w[1], w[2], storage(m, w[3]));
            continue;
         }
         break;
      case SpvOpControlBarrier: {
         const uint32_t semantics = m->ids[w[3]].barrier_semantics;
         if (semantics) {
            EMIT(out, SpvOpControlBarrier, w[1], w[2], semantics);
            continue;
         }
         break;
      }
      case SpvOpMemoryBarrier: {
         const uint32_t semantics = m->ids[w[2]].barrier_semantics;
         if (semantics) {
            EMIT(out, SpvOpMemoryBarrier, w[1], semantics);
            continue;
         }
         break;
      }
      default: break;
      }
      append(out, length(w), w);
   }
}

static VkResult
lower_module(struct module *m, uint32_t domain, uint32_t flags, VkShaderModuleCreateInfo *shader)
{
   uint32_t annotations[128], declarations[512], wrapper[6144];
   struct writer body = { .words = wrapper, .capacity = sizeof(wrapper) / sizeof(*wrapper) };
   struct lowering l = {
      .module = m, .next = m->bound, .body = &body,
      .annotations = { .words = annotations, .capacity = sizeof(annotations) / sizeof(*annotations) },
      .declarations = { .words = declarations, .capacity = sizeof(declarations) / sizeof(*declarations) },
   };
   if (length(m->entry) > UINT16_MAX - 10)
      return VK_ERROR_FEATURE_NOT_PRESENT;
   setup(&l);
   if (!prepare_barriers(&l))
      return VK_ERROR_FEATURE_NOT_PRESENT;
   EMIT(&body, SpvOpFunction, m->void_type, l.entry, SpvFunctionControlMaskNone, m->void_function);
   EMIT(&body, SpvOpLabel, l.next++);
   const uint32_t xyz = load(&l, m->uv3, l.group);
   const uint32_t patch = RESULT(&l, SpvOpCompositeExtract, m->u32, xyz, 0);
   const uint32_t lane = load(&l, m->u32, l.lane);
   if (m->stage == SpvExecutionModelVertex) {
      vertex_body(&l, patch, lane);
   } else {
      const uint32_t id = l.arguments ? primitive_id(&l, patch) : 0;
      if (m->primitive.id)
         store_integer_input(&l, m->primitive, id);
      if (m->patch_vertices.id) {
         const uint32_t count = m->stage == SpvExecutionModelTessellationControl ?
            m->input_control_points : m->vertices;
         store_integer_input(&l, m->patch_vertices, literal(&l, count));
      }
      if (m->stage == SpvExecutionModelTessellationControl)
         control_body(&l, patch, lane, domain, flags);
      else
         evaluation_body(&l, patch, lane, domain, id);
   }
   emit(&body, SpvOpReturn, 0, NULL);
   emit(&body, SpvOpFunctionEnd, 0, NULL);
   if (body.failed || l.annotations.failed || l.declarations.failed)
      return VK_ERROR_FEATURE_NOT_PRESENT;

   const size_t extra = 16 + l.annotations.count + l.declarations.count + body.count;
   if (m->count > SIZE_MAX / sizeof(uint32_t) - extra)
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   struct writer out = { .capacity = m->count + extra };
   out.words = malloc(out.capacity * sizeof(uint32_t));
   if (!out.words)
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   append(&out, HEADER_WORDS, m->words);
   out.words[3] = l.next;
   copy_module(&out, &l);
   append(&out, body.count, body.words);
   if (out.failed) {
      free(out.words);
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   }
   *shader = (VkShaderModuleCreateInfo) {
      .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
      .codeSize = out.count * sizeof(uint32_t), .pCode = out.words,
   };
   return VK_SUCCESS;
}

static bool
compatible(struct interface producer, struct interface consumer)
{
   return !consumer.id || (producer.id && consumer.location == producer.location && consumer.elements <= producer.elements);
}

VkResult
vn_tess_lower(const VkShaderModuleCreateInfo *control, const char *control_entry,
              const VkShaderModuleCreateInfo *evaluation, const char *evaluation_entry,
              uint32_t input_control_points, const struct vn_tess_geometry *geometry,
              struct vn_tess_lowered *lowered)
{
   struct module c = { 0 }, e = { 0 };
   *lowered = (struct vn_tess_lowered){ 0 };
   if (!input_control_points || input_control_points > VN_TESS_MAX_CONTROL_POINTS)
      return VK_ERROR_FEATURE_NOT_PRESENT;
   VkResult result = read_module(control, control_entry, SpvExecutionModelTessellationControl, NULL, &c);
   if (result != VK_SUCCESS)
      goto finish;
   result = read_module(evaluation, evaluation_entry, SpvExecutionModelTessellationEvaluation, NULL, &e);
   if (result != VK_SUCCESS)
      goto finish;
   result = VK_ERROR_FEATURE_NOT_PRESENT;
   if ((e.domain != UNSET && !set_mode(&c.domain, e.domain)) ||
       (e.spacing != UNSET && !set_mode(&c.spacing, e.spacing)) ||
       (e.winding != UNSET && !set_mode(&c.winding, e.winding)) ||
       (e.vertices != UNSET && !set_mode(&c.vertices, e.vertices)) ||
       c.domain == UNSET || c.spacing == UNSET || !c.vertices || c.vertices > VN_TESS_MAX_CONTROL_POINTS ||
       c.input.elements < input_control_points || c.control_points.elements != c.vertices ||
       e.control_points.elements < c.vertices || c.control_points.location != e.control_points.location ||
       (c.domain != VN_TESS_ISOLINE && (c.winding == UNSET || !c.inner.id)) ||
       !compatible(c.patch, e.patch) ||
       !map_uniforms(&c, lowered) || !map_uniforms(&e, lowered) || !map_xfb(&e, lowered))
      goto finish;
   c.input_control_points = e.input_control_points = input_control_points;
   e.vertices = c.vertices;
   lowered->input_control_points = input_control_points;
   const bool points = c.point_mode || e.point_mode;
   const uint32_t flags = c.spacing | (points ? VN_TESS_OUTPUT_POINTS : 0) | (c.winding == UNSET ? 0 : c.winding);
   lowered->topology = points ? VK_PRIMITIVE_TOPOLOGY_POINT_LIST : c.domain == VN_TESS_ISOLINE ?
                       VK_PRIMITIVE_TOPOLOGY_LINE_LIST : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
   e.primitive_vertices = points ? 1 : c.domain == VN_TESS_ISOLINE ? 2 : 3;
   if (geometry) {
      if (lowered->topology != geometry->topology || e.xfb)
         goto finish;
      e.geometry_patch_id = geometry->patch_id;
      e.geometry_invocations = geometry->invocations;
   }
   result = lower_module(&c, c.domain, flags, &lowered->control);
   if (result != VK_SUCCESS)
      goto finish;
   result = lower_module(&e, c.domain, flags, &lowered->evaluation);
   if (result != VK_SUCCESS) {
      free((void *)lowered->control.pCode);
      *lowered = (struct vn_tess_lowered){ 0 };
      goto finish;
   }
finish:
   free(c.ids);
   free(e.ids);
   return result;
}

static VkResult
lower_vertex(const VkShaderModuleCreateInfo *source, const char *entry, const struct vn_vertex_capture_layout *layout,
              struct vn_tess_lowered *lowered, VkShaderModuleCreateInfo *compute)
{
   struct module vertex = { 0 };
   *compute = (VkShaderModuleCreateInfo){ 0 };
   const uint32_t uniform_count = lowered->uniform_count;
   VkResult result = read_module(source, entry, SpvExecutionModelVertex, layout, &vertex);
   if (result == VK_SUCCESS) {
      vertex.input_control_points = lowered->input_control_points;
      result = vertex.input_control_points && vertex.input_control_points <= VN_TESS_MAX_CONTROL_POINTS &&
         map_uniforms(&vertex, lowered) ? lower_module(&vertex, 0, 0, compute) : VK_ERROR_FEATURE_NOT_PRESENT;
   }
   if (result != VK_SUCCESS)
      lowered->uniform_count = uniform_count;
   free(vertex.ids);
   return result;
}

VkResult
vn_tess_lower_vertex(const VkShaderModuleCreateInfo *source, const char *entry,
                     struct vn_tess_lowered *lowered, VkShaderModuleCreateInfo *compute)
{
   return lower_vertex(source, entry, NULL, lowered, compute);
}

VkResult
vn_tess_lower_vertex_captured(const VkShaderModuleCreateInfo *source, const char *entry,
                              const struct vn_vertex_capture_layout *layout,
                              struct vn_tess_lowered *lowered, VkShaderModuleCreateInfo *compute)
{
   return lower_vertex(source, entry, layout, lowered, compute);
}

static const uint32_t *
find_instruction(const uint32_t *begin, const uint32_t *end, SpvOp opcode, uint32_t operand, uint32_t value)
{
   for (const uint32_t *w = begin; w < end; w += length(w)) {
      if (op(w) == opcode && length(w) > operand && w[operand] == value)
         return w;
   }
   return NULL;
}

static VkResult
write_geometry_replay(const VkShaderModuleCreateInfo *source, const uint32_t *entry,
                      const uint32_t *types, const uint32_t *functions,
                      const uint32_t *primitive, uint32_t vertices, VkShaderModuleCreateInfo *replay)
{
   const uint32_t *code = source->pCode, *end = code + source->codeSize / sizeof(*code);
   const uint32_t *ptr = find_instruction(types, functions, SpvOpTypePointer, 1, primitive[1]);
   const uint32_t *integer = ptr && length(ptr) == 4 ?
      find_instruction(types, functions, SpvOpTypeInt, 1, ptr[3]) : NULL;
   const uint32_t *main = find_instruction(functions, end, SpvOpFunction, 2, entry[2]);
   if (!integer || length(integer) != 4 || integer[2] != 32 ||
       !main || length(main) != 5 || length(entry) == UINT16_MAX)
      return VK_ERROR_FEATURE_NOT_PRESENT;

   const uint32_t scalar = integer[1];
   uint32_t next = code[3];
   const uint32_t wrapper = next++, label = next++, input = next++;
   const uint32_t zero = next++, size = next++, array = next++, array_ptr = next++;
   const uint32_t address = next++, value = next++, call = next++;
   uint32_t unsigned_type = 0, input_ptr = 0, private_ptr = 0;
   for (const uint32_t *w = types; w < functions; w += length(w)) {
      if (op(w) == SpvOpTypeInt && length(w) == 4 && w[2] == 32 && !w[3])
         unsigned_type = w[1];
      if (op(w) == SpvOpTypePointer && length(w) == 4) {
         if (w[2] == SpvStorageClassPrivate && w[3] == scalar)
            private_ptr = w[1];
         if (w[2] == SpvStorageClassInput && w[3] == unsigned_type)
            input_ptr = w[1];
      }
   }

   const size_t count = end - code;
   if (count > SIZE_MAX / sizeof(uint32_t) - 80)
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   struct writer out = { .capacity = count + 80 };
   out.words = malloc(out.capacity * sizeof(uint32_t));
   if (!out.words)
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   append(&out, HEADER_WORDS, code);
   for (const uint32_t *w = code + HEADER_WORDS; w < end; w += length(w)) {
      if (w == entry) {
         const uint32_t header[] = { ((length(w) + 1) << SpvWordCountShift) | SpvOpEntryPoint,
                                     SpvExecutionModelGeometry, wrapper };
         append(&out, 3, header);
         append(&out, length(w) - 3, w + 3);
         append(&out, 1, &input);
         continue;
      }
      if ((op(w) == SpvOpExecutionMode || op(w) == SpvOpExecutionModeId) &&
          length(w) >= 3 && w[1] == entry[2]) {
         append(&out, 1, w);
         append(&out, 1, &wrapper);
         append(&out, length(w) - 2, w + 2);
         continue;
      }
      if (op(w) == SpvOpDecorate && length(w) >= 3 && w[1] == primitive[2] &&
          (w[2] == SpvDecorationBuiltIn || w[2] == SpvDecorationFlat))
         continue;
      if (w == primitive)
         continue;
      if (w == types) {
         EMIT(&out, SpvOpDecorate, input, SpvDecorationLocation, VN_TESS_GEOMETRY_PATCH_LOCATION);
         EMIT(&out, SpvOpDecorate, input, SpvDecorationFlat);
      }
      if (w == functions) {
         if (!unsigned_type) {
            unsigned_type = next++;
            EMIT(&out, SpvOpTypeInt, unsigned_type, 32, 0);
         }
         if (!input_ptr) {
            input_ptr = next++;
            EMIT(&out, SpvOpTypePointer, input_ptr, SpvStorageClassInput, unsigned_type);
         }
         if (!private_ptr) {
            private_ptr = next++;
            EMIT(&out, SpvOpTypePointer, private_ptr, SpvStorageClassPrivate, scalar);
         }
         EMIT(&out, SpvOpVariable, private_ptr, primitive[2], SpvStorageClassPrivate);
         EMIT(&out, SpvOpConstant, unsigned_type, zero, 0);
         EMIT(&out, SpvOpConstant, unsigned_type, size, vertices);
         EMIT(&out, SpvOpTypeArray, array, unsigned_type, size);
         EMIT(&out, SpvOpTypePointer, array_ptr, SpvStorageClassInput, array);
         EMIT(&out, SpvOpVariable, array_ptr, input, SpvStorageClassInput);
      }
      append(&out, length(w), w);
   }
   /* Every vertex of a replay draw carries the same original patch number. */
   EMIT(&out, SpvOpFunction, main[1], wrapper, SpvFunctionControlMaskNone, main[4]);
   EMIT(&out, SpvOpLabel, label);
   EMIT(&out, SpvOpAccessChain, input_ptr, address, input, zero);
   EMIT(&out, SpvOpLoad, unsigned_type, value, address);
   uint32_t patch = value;
   if (scalar != unsigned_type) {
      patch = next++;
      EMIT(&out, SpvOpBitcast, scalar, patch, value);
   }
   EMIT(&out, SpvOpStore, primitive[2], patch);
   EMIT(&out, SpvOpFunctionCall, main[1], call, entry[2]);
   emit(&out, SpvOpReturn, 0, NULL);
   emit(&out, SpvOpFunctionEnd, 0, NULL);
   if (out.failed) {
      free(out.words);
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   }
   out.words[3] = next;
   *replay = (VkShaderModuleCreateInfo){ .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                       .codeSize = out.count * sizeof(uint32_t), .pCode = out.words };
   return VK_SUCCESS;
}

VkResult
vn_tess_replay_geometry(const VkShaderModuleCreateInfo *source, const char *name, struct vn_tess_geometry *geometry)
{
   const uint32_t *code = source->pCode;
   const size_t count = source->codeSize / sizeof(*code);
   if (!code || source->codeSize % sizeof(*code) || count < HEADER_WORDS || code[0] != SpvMagicNumber ||
       code[1] < 0x00010400 || !code[3] || code[3] > MAX_IDS)
      return VK_ERROR_FEATURE_NOT_PRESENT;

   const uint32_t *entry = NULL, *interfaces = NULL, *types = NULL, *functions = NULL;
   uint32_t vertices = 0, invocations = 1, max_vertices = 0;
   bool xfb = false, unsupported_pointer_uses = false;
   for (const uint32_t *w = code + HEADER_WORDS, *end = code + count; w < end; w += length(w)) {
      if (!length(w) || length(w) > end - w)
         return VK_ERROR_FEATURE_NOT_PRESENT;
      switch (op(w)) {
      case SpvOpCapability:
         if (length(w) == 2)
            unsupported_pointer_uses |= w[1] == SpvCapabilityVariablePointers ||
                                        w[1] == SpvCapabilityVariablePointersStorageBuffer;
         break;
      case SpvOpEntryPoint: {
         if (entry || length(w) < 4 || w[1] != SpvExecutionModelGeometry)
            return VK_ERROR_FEATURE_NOT_PRESENT;
         const char *begin = (const char *)(w + 3);
         const char *nul = memchr(begin, 0, (length(w) - 3) * sizeof(*w));
         if (!nul || strcmp(begin, name))
            return VK_ERROR_FEATURE_NOT_PRESENT;
         entry = w;
         interfaces = w + 4 + (nul - begin) / sizeof(*w);
         break;
      }
      case SpvOpExecutionMode:
         if (length(w) < 3 || !entry || w[1] != entry[2])
            return VK_ERROR_FEATURE_NOT_PRESENT;
         switch (w[2]) {
         case SpvExecutionModeInputPoints: vertices = 1; break;
         case SpvExecutionModeInputLines: vertices = 2; break;
         case SpvExecutionModeTriangles: vertices = 3; break;
         case SpvExecutionModeXfb: xfb = true; break;
         case SpvExecutionModeInvocations:
            if (length(w) != 4 || !w[3])
               return VK_ERROR_FEATURE_NOT_PRESENT;
            invocations = w[3];
            break;
         case SpvExecutionModeOutputVertices:
            if (length(w) != 4 || !w[3])
               return VK_ERROR_FEATURE_NOT_PRESENT;
            max_vertices = w[3];
            break;
         }
         break;
      case SpvOpFunction:
         if (!functions)
            functions = w;
         break;
      case SpvOpGroupDecorate:
      case SpvOpGroupMemberDecorate:
      case SpvOpDecorateId:
         return VK_ERROR_FEATURE_NOT_PRESENT;
      case SpvOpFunctionParameter:
         unsupported_pointer_uses = true;
         break;
      case SpvOpMemberDecorate:
         if (length(w) < 4 || w[3] == SpvDecorationLocation || w[3] == SpvDecorationXfbBuffer ||
             (w[3] == SpvDecorationBuiltIn && length(w) == 5 && w[4] == SpvBuiltInPrimitiveId))
            return VK_ERROR_FEATURE_NOT_PRESENT;
         break;
      default:
         if (!types && op(w) >= SpvOpTypeVoid && op(w) <= SpvOpTypeForwardPointer)
            types = w;
         break;
      }
   }
   if (!entry || !types || !functions || !vertices || !max_vertices)
      return VK_ERROR_FEATURE_NOT_PRESENT;

   uint32_t buffers = 0, stride = UNSET;
   bool consistent_stride = true;
   const uint32_t *primitive = NULL;
   bool reserved_location = false;
   for (const uint32_t *id = interfaces; id < entry + length(entry); id++) {
      const uint32_t *var = find_instruction(types, functions, SpvOpVariable, 2, *id);
      if (!var || length(var) < 4)
         return VK_ERROR_FEATURE_NOT_PRESENT;
      const bool output = var[3] == SpvStorageClassOutput;
      const uint32_t *pointer = output ? find_instruction(types, functions, SpvOpTypePointer, 1, var[1]) : NULL;
      const uint32_t output_type = pointer && length(pointer) == 4 ? pointer[3] : 0;
      bool captured = false;
      uint32_t buffer = UNSET, output_stride = UNSET;
      for (const uint32_t *w = entry; w < types; w += length(w)) {
         if (output_type && op(w) == SpvOpMemberDecorate && length(w) == 5 &&
             w[1] == output_type && w[3] == SpvDecorationOffset)
            captured = true;
         if (op(w) != SpvOpDecorate || length(w) != 4 || w[1] != *id)
            continue;
         if (var[3] == SpvStorageClassInput) {
            if (w[2] == SpvDecorationBuiltIn && w[3] == SpvBuiltInPrimitiveId)
               primitive = var;
            if (w[2] == SpvDecorationLocation && w[3] >= VN_TESS_GEOMETRY_PATCH_LOCATION)
               reserved_location = true;
         } else if (output) {
            if (w[2] == SpvDecorationOffset)
               captured = true;
            if (w[2] == SpvDecorationXfbBuffer)
               buffer = w[3];
            if (w[2] == SpvDecorationXfbStride)
               output_stride = w[3];
         }
      }
      /* Buffer and stride decorations can also appear on uncaptured
       * outputs. Offset identifies the fields written to the stream. */
      if (!captured)
         continue;
      if (buffer >= 32 || output_stride == UNSET)
         return VK_ERROR_FEATURE_NOT_PRESENT;
      buffers |= 1u << buffer;
      consistent_stride &= set_mode(&stride, output_stride);
   }
   if (xfb != (buffers != 0) ||
       (primitive && (length(primitive) != 4 || reserved_location || unsupported_pointer_uses)))
      return VK_ERROR_FEATURE_NOT_PRESENT;
   *geometry = (struct vn_tess_geometry) {
      .replay = *source, .xfb_buffers = buffers, .invocations = invocations, .patch_id = primitive != NULL,
      .max_vertices = max_vertices,
      .xfb_stride = consistent_stride && stride != UNSET ? stride : 0,
      .topology = vertices == 1 ? VK_PRIMITIVE_TOPOLOGY_POINT_LIST :
                  vertices == 2 ? VK_PRIMITIVE_TOPOLOGY_LINE_LIST : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
   };
   return primitive ? write_geometry_replay(source, entry, types, functions, primitive, vertices, &geometry->replay)
                    : VK_SUCCESS;
}

VkResult
vn_tess_replay_xfb(const VkShaderModuleCreateInfo *source,
                   const struct vn_tess_xfb_field xfb[VN_TESS_RASTER_VERTEX_VECTORS],
                   VkShaderModuleCreateInfo *replay)
{
   const uint32_t *code = source->pCode;
   const size_t count = source->codeSize / sizeof(*code);
   uint32_t outputs[VN_TESS_RASTER_VERTEX_VECTORS] = { 0 };
   if (!code || source->codeSize % sizeof(*code) || count < HEADER_WORDS || code[0] != SpvMagicNumber)
      return VK_ERROR_FEATURE_NOT_PRESENT;
   for (size_t offset = HEADER_WORDS; offset < count;) {
      const uint32_t *w = code + offset;
      const uint32_t len = length(w);
      if (!len || len > count - offset)
         return VK_ERROR_FEATURE_NOT_PRESENT;
      if (op(w) == SpvOpDecorate && len == 4 && w[2] == SpvDecorationOffset) {
         const uint32_t slot = w[3] / sizeof(float[4]);
         if (slot >= VN_TESS_RASTER_VERTEX_VECTORS || w[3] % sizeof(float[4]) || outputs[slot])
            return VK_ERROR_FEATURE_NOT_PRESENT;
         outputs[slot] = w[1];
      }
      offset += len;
   }
   for (uint32_t slot = 0; slot < VN_TESS_RASTER_VERTEX_VECTORS; slot++) {
      if (!outputs[slot])
         return VK_ERROR_FEATURE_NOT_PRESENT;
   }

   struct writer out = { .capacity = count, .words = malloc(source->codeSize) };
   if (!out.words)
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   append(&out, HEADER_WORDS, code);
   for (size_t offset = HEADER_WORDS; offset < count; offset += length(code + offset)) {
      const uint32_t *w = code + offset;
      if (op(w) == SpvOpDecorate && length(w) == 4 &&
          (w[2] == SpvDecorationXfbBuffer || w[2] == SpvDecorationXfbStride || w[2] == SpvDecorationOffset)) {
         for (uint32_t slot = 0; slot < VN_TESS_RASTER_VERTEX_VECTORS; slot++) {
            if (outputs[slot] != w[1] || !xfb[slot].stride)
               continue;
            const uint32_t value = w[2] == SpvDecorationXfbBuffer ? xfb[slot].binding :
                                   w[2] == SpvDecorationXfbStride ? xfb[slot].stride : xfb[slot].offset;
            EMIT(&out, SpvOpDecorate, w[1], w[2], value);
         }
         continue;
      }
      append(&out, length(w), w);
   }
   *replay = (VkShaderModuleCreateInfo) {
      .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
      .codeSize = out.count * sizeof(uint32_t), .pCode = out.words,
   };
   return VK_SUCCESS;
}

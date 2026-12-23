/* SPDX-License-Identifier: MIT */
#include "vn_xfb_position.h"

#include <stdlib.h>
#include <string.h>

#include "compiler/spirv/spirv.h"

struct xfb_shader {
   const uint32_t *code;
   const uint32_t *end;
   const uint32_t *interfaces;
   const uint32_t *interfaces_end;
   uint32_t entry;
   bool xfb;
};

static inline uint32_t
op(const uint32_t *word)
{
   return *word & 0xffff;
}

static inline uint32_t
words(const uint32_t *word)
{
   return *word >> 16;
}

static bool
parse_shader(struct xfb_shader *shader, const VkShaderModuleCreateInfo *info,
             SpvExecutionModel model, const char *entry)
{
   if (!info->pCode || info->codeSize % sizeof(uint32_t) ||
       info->codeSize < 5 * sizeof(uint32_t) || info->pCode[0] != SpvMagicNumber)
      return false;

   shader->code = info->pCode;
   shader->end = shader->code + info->codeSize / sizeof(uint32_t);
   for (const uint32_t *w = shader->code + 5; w < shader->end; w += words(w)) {
      if (!words(w) || words(w) > shader->end - w)
         return false;
      switch (op(w)) {
      case SpvOpEntryPoint: {
         if (words(w) < 4 || w[1] != model)
            break;
         const char *name = (const char *)(w + 3);
         const char *end = memchr(name, 0, (words(w) - 3) * sizeof(uint32_t));
         if (!end)
            return false;
         if (!strcmp(entry, name)) {
            shader->entry = w[2];
            shader->interfaces = w + 4 + (end - name) / sizeof(uint32_t);
            shader->interfaces_end = w + words(w);
         }
         break;
      }
      case SpvOpExecutionMode:
         if (words(w) == 3 && w[1] == shader->entry && w[2] == SpvExecutionModeXfb)
            shader->xfb = true;
         break;
      case SpvOpGroupDecorate:
      case SpvOpGroupMemberDecorate:
         return false;
      }
   }
   return shader->entry != 0;
}

static const uint32_t *
decoration(const struct xfb_shader *shader, uint32_t id, SpvDecoration decor)
{
   for (const uint32_t *w = shader->code + 5; w < shader->end; w += words(w)) {
      if (op(w) == SpvOpDecorate && words(w) == 4 && w[1] == id && w[2] == decor)
         return w;
   }
   return NULL;
}

static const uint32_t *
variable(const struct xfb_shader *shader, uint32_t id, SpvStorageClass storage)
{
   for (const uint32_t *w = shader->code + 5; w < shader->end; w += words(w)) {
      if (op(w) == SpvOpVariable && words(w) >= 4 && w[2] == id && w[3] == storage)
         return w;
   }
   return NULL;
}

static const uint32_t *
type_decl(const struct xfb_shader *shader, uint32_t id)
{
   for (const uint32_t *w = shader->code + 5; w < shader->end; w += words(w)) {
      if (op(w) >= SpvOpTypeVoid && op(w) <= SpvOpTypeFunction && words(w) >= 2 &&
          w[1] == id)
         return w;
   }
   return NULL;
}

static bool
varying_type(const struct xfb_shader *shader, const uint32_t *var,
             bool per_vertex, bool require_position)
{
   const uint32_t *type = type_decl(shader, var[1]);
   if (!type || op(type) != SpvOpTypePointer || words(type) != 4)
      return false;
   type = type_decl(shader, type[3]);
   if (per_vertex) {
      if (!type || op(type) != SpvOpTypeArray || words(type) != 4)
         return false;
      type = type_decl(shader, type[2]);
   }
   if (type && op(type) == SpvOpTypeVector && words(type) == 4) {
      if (require_position && type[3] != 4)
         return false;
      type = type_decl(shader, type[2]);
   } else if (require_position) {
      return false;
   }
   /* Every accepted non-builtin input fits in one location. */
   return type && words(type) >= 3 && type[2] == 32 &&
          (op(type) == SpvOpTypeFloat || (!require_position && op(type) == SpvOpTypeInt));
}

static const uint32_t *
position(const struct xfb_shader *shader, SpvStorageClass storage)
{
   for (const uint32_t *id = shader->interfaces; id < shader->interfaces_end; ++id) {
      const uint32_t *builtin = decoration(shader, *id, SpvDecorationBuiltIn);
      if (builtin && builtin[3] == SpvBuiltInPosition && variable(shader, *id, storage))
         return builtin;
   }
   return NULL;
}

struct xfb_position_field {
   const uint32_t *var;
   const uint32_t *vector;
   const uint32_t *array;
   const uint32_t *member;
};

static struct xfb_position_field
position_field(const struct xfb_shader *shader, SpvStorageClass storage, bool per_vertex)
{
   for (const uint32_t *id = shader->interfaces; id < shader->interfaces_end; ++id) {
      const uint32_t *var = variable(shader, *id, storage);
      const uint32_t *ptr = var ? type_decl(shader, var[1]) : NULL;
      if (!ptr || op(ptr) != SpvOpTypePointer || words(ptr) != 4)
         continue;
      const uint32_t *type = type_decl(shader, ptr[3]);
      const uint32_t *array = NULL, *member = NULL;
      if (per_vertex) {
         if (!type || op(type) != SpvOpTypeArray || words(type) != 4)
            continue;
         array = type;
         type = type_decl(shader, array[2]);
      }
      const uint32_t *builtin = decoration(shader, *id, SpvDecorationBuiltIn);
      if (!builtin || builtin[3] != SpvBuiltInPosition) {
         if (!type || op(type) != SpvOpTypeStruct)
            continue;
         for (const uint32_t *w = shader->code + 5; w < shader->end; w += words(w)) {
            if (op(w) == SpvOpMemberDecorate && words(w) == 5 && w[1] == type[1] &&
                w[2] < words(type) - 2 && w[3] == SpvDecorationBuiltIn && w[4] == SpvBuiltInPosition) {
               member = w;
               break;
            }
         }
         if (!member)
            continue;
         type = type_decl(shader, type[2 + member[2]]);
      }
      const uint32_t *scalar = type && op(type) == SpvOpTypeVector && words(type) == 4 && type[3] == 4 ?
         type_decl(shader, type[2]) : NULL;
      if (scalar && op(scalar) == SpvOpTypeFloat && words(scalar) == 3 && scalar[2] == 32)
         return (struct xfb_position_field) { var, type, array, member };
   }
   return (struct xfb_position_field) { 0 };
}

static uint32_t
literal(const struct xfb_shader *shader, uint32_t id)
{
   for (const uint32_t *w = shader->code + 5; w < shader->end; w += words(w)) {
      if (op(w) == SpvOpConstant && words(w) == 4 && w[2] == id)
         return w[3];
   }
   return UINT32_MAX;
}

bool
vn_xfb_vertex_position_member(const VkShaderModuleCreateInfo *source, const char *entry,
                              uint32_t *variable, uint32_t *member)
{
   struct xfb_shader shader = { 0 };
   if (!parse_shader(&shader, source, SpvExecutionModelVertex, entry) || shader.xfb)
      return false;

   const struct xfb_position_field field = position_field(&shader, SpvStorageClassOutput, false);
   if (!field.member)
      return false;

   const uint32_t block = field.var[2];
   const uint32_t index = field.member[2];
   bool in_function = false, used = false;
   for (const uint32_t *w = shader.code + 5; w < shader.end; w += words(w)) {
      const uint32_t opcode = op(w);
      in_function |= opcode == SpvOpFunction;
      if (!in_function || opcode == SpvOpLine || opcode == SpvOpNoLine)
         continue;

      /* An output block can only lose its interface decorations if the
       * actual vertex output is restricted to the Position member. Treat
       * whole-object or unrecognised references as native-only.
       */
      for (unsigned i = 1; i < words(w); i++) {
         if (w[i] != block)
            continue;
         if (i != 3 || words(w) < 5 ||
             (opcode != SpvOpAccessChain && opcode != SpvOpInBoundsAccessChain) ||
             literal(&shader, w[4]) != index)
            return false;
         used = true;
      }
   }
   if (!used)
      return false;

   *variable = block;
   *member = index;
   return true;
}

/* Component accounting for the interfaces used by ordinary GS replay. */
static uint32_t
position_components(const struct xfb_shader *shader, const uint32_t *type, unsigned depth)
{
   if (!type || !depth)
      return 0;
   switch (op(type)) {
   case SpvOpTypeFloat:
   case SpvOpTypeInt:
      return words(type) >= 3 && (type[2] == 32 || type[2] == 64) ? type[2] / 32 : 0;
   case SpvOpTypeVector:
   case SpvOpTypeMatrix:
   case SpvOpTypeArray: {
      if (words(type) != 4)
         return 0;
      const uint32_t element = position_components(shader, type_decl(shader, type[2]), depth - 1);
      const uint32_t count = op(type) == SpvOpTypeArray ? literal(shader, type[3]) : type[3];
      return count && element <= UINT32_MAX / count ? element * count : 0;
   }
   case SpvOpTypeStruct: {
      uint32_t count = 0;
      for (unsigned i = 2; i < words(type); ++i) {
         const uint32_t part = position_components(shader, type_decl(shader, type[i]), depth - 1);
         if (!part || part > UINT32_MAX - count)
            return 0;
         count += part;
      }
      return count;
   }
   default:
      return 0;
   }
}

static bool
can_add_position_varying(const struct xfb_shader *shader, SpvStorageClass storage, bool per_vertex,
                         uint32_t location, uint32_t component_limit)
{
   uint64_t components = 4;
   for (const uint32_t *id = shader->interfaces; id < shader->interfaces_end; ++id) {
      const uint32_t *var = variable(shader, *id, storage);
      if (!var)
         continue;
      const uint32_t *ptr = type_decl(shader, var[1]);
      if (!ptr || op(ptr) != SpvOpTypePointer || words(ptr) != 4)
         return false;
      const uint32_t *type = type_decl(shader, ptr[3]);
      const uint32_t *loc = decoration(shader, *id, SpvDecorationLocation);
      if (per_vertex && type && op(type) == SpvOpTypeArray && words(type) == 4)
         type = type_decl(shader, type[2]);
      if (loc) {
         /* Check simple locations exactly and leave aggregates on their existing path. */
         if (loc[3] == location || !varying_type(shader, var, per_vertex, false))
            return false;
      } else if (type && op(type) == SpvOpTypeStruct) {
         for (const uint32_t *w = shader->code + 5; w < shader->end; w += words(w)) {
            if (op(w) == SpvOpMemberDecorate && words(w) == 5 && w[1] == type[1] &&
                w[3] == SpvDecorationLocation)
               return false;
         }
      }
      const uint32_t count = position_components(shader, type, 4);
      if (!count)
         return false;
      components += count;
   }
   return components <= component_limit;
}

static bool
vn_shader_has_distance(const VkShaderModuleCreateInfo *source, SpvCapability capability)
{
   const uint32_t *code = source->pCode;
   if (!code || source->codeSize % sizeof(*code) || source->codeSize < 5 * sizeof(*code) ||
       code[0] != SpvMagicNumber)
      return true;
   const uint32_t *end = code + source->codeSize / sizeof(*code);
   for (const uint32_t *w = code + 5; w < end; w += words(w)) {
      if (!words(w) || words(w) > end - w ||
          (op(w) == SpvOpCapability && words(w) == 2 && w[1] == capability))
         return true;
   }
   return false;
}

bool
vn_shader_has_cull_distance(const VkShaderModuleCreateInfo *source)
{
   return vn_shader_has_distance(source, SpvCapabilityCullDistance);
}

bool
vn_shader_has_clip_distance(const VkShaderModuleCreateInfo *source)
{
   return vn_shader_has_distance(source, SpvCapabilityClipDistance);
}

static uint32_t
distance_flag(uint32_t builtin)
{
   if (builtin == SpvBuiltInClipDistance)
      return VN_GEOMETRY_OUTPUT_CLIP_DISTANCE;
   if (builtin == SpvBuiltInCullDistance)
      return VN_GEOMETRY_OUTPUT_CULL_DISTANCE;
   return 0;
}

static SpvExecutionModel
pre_raster_stage_model(VkShaderStageFlagBits stage)
{
   switch (stage) {
   case VK_SHADER_STAGE_VERTEX_BIT: return SpvExecutionModelVertex;
   case VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT: return SpvExecutionModelTessellationEvaluation;
   case VK_SHADER_STAGE_GEOMETRY_BIT: return SpvExecutionModelGeometry;
   default: return SpvExecutionModelMax;
   }
}

uint32_t
vn_shader_output_distances(const VkShaderModuleCreateInfo *source,
                           VkShaderStageFlagBits stage, const char *entry)
{
   const uint32_t capable =
      (vn_shader_has_clip_distance(source) ? VN_GEOMETRY_OUTPUT_CLIP_DISTANCE : 0) |
      (vn_shader_has_cull_distance(source) ? VN_GEOMETRY_OUTPUT_CULL_DISTANCE : 0);
   if (!capable)
      return 0;

   const SpvExecutionModel model = pre_raster_stage_model(stage);
   struct xfb_shader shader = { 0 };
   if (model == SpvExecutionModelMax || !parse_shader(&shader, source, model, entry))
      return capable;

   uint32_t outputs = 0;
   for (const uint32_t *id = shader.interfaces; id < shader.interfaces_end; ++id) {
      const uint32_t *var = variable(&shader, *id, SpvStorageClassOutput);
      if (!var)
         continue;
      const uint32_t *builtin = decoration(&shader, *id, SpvDecorationBuiltIn);
      if (builtin)
         outputs |= distance_flag(builtin[3]);
      const uint32_t *pointer = type_decl(&shader, var[1]);
      if (!pointer || op(pointer) != SpvOpTypePointer || words(pointer) != 4)
         return capable;
      for (const uint32_t *w = shader.code + 5; w < shader.end; w += words(w)) {
         if (op(w) == SpvOpMemberDecorate && words(w) == 5 && w[1] == pointer[3] &&
             w[3] == SpvDecorationBuiltIn)
            outputs |= distance_flag(w[4]);
      }
   }
   return outputs & capable;
}

uint32_t
vn_xfb_primitive_vertices(const VkShaderModuleCreateInfo *source,
                          VkShaderStageFlagBits stage, const char *entry)
{
   if (stage != VK_SHADER_STAGE_GEOMETRY_BIT && stage != VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT)
      return 0;
   const bool geometry = stage == VK_SHADER_STAGE_GEOMETRY_BIT;
   const SpvExecutionModel model = geometry ? SpvExecutionModelGeometry : SpvExecutionModelTessellationEvaluation;
   struct xfb_shader shader = { 0 };
   if (!parse_shader(&shader, source, model, entry))
      return 0;

   uint32_t vertices = 0;
   for (const uint32_t *w = shader.code + 5; w < shader.end; w += words(w)) {
      if (op(w) != SpvOpExecutionMode || words(w) != 3 || w[1] != shader.entry)
         continue;
      if (geometry) {
         if (w[2] == SpvExecutionModeOutputPoints)
            return 1;
         if (w[2] == SpvExecutionModeOutputLineStrip)
            return 2;
         if (w[2] == SpvExecutionModeOutputTriangleStrip)
            return 3;
      } else {
         if (w[2] == SpvExecutionModePointMode)
            return 1;
         if (w[2] == SpvExecutionModeIsolines)
            vertices = 2;
         if (w[2] == SpvExecutionModeTriangles || w[2] == SpvExecutionModeQuads)
            vertices = 3;
      }
   }
   return vertices;
}

VkResult
vn_xfb_mark_position(const VkShaderModuleCreateInfo *source, VkShaderStageFlagBits stage,
                     const char *entry, VkShaderModuleCreateInfo *marked)
{
   const SpvExecutionModel model = pre_raster_stage_model(stage);
   struct xfb_shader shader = { 0 };
   if (model == SpvExecutionModelMax || !parse_shader(&shader, source, model, entry) || shader.xfb)
      return VK_NOT_READY;

   const uint32_t *mode = NULL, *annotation = NULL, *member = NULL;
   uint32_t entries = 0;
   for (const uint32_t *w = shader.code + 5; w < shader.end; w += words(w)) {
      if (op(w) == SpvOpEntryPoint) {
         ++entries;
         mode = w + words(w);
      }
      if (!annotation && (op(w) == SpvOpDecorate || op(w) == SpvOpMemberDecorate))
         annotation = w;
      if (op(w) == SpvOpEmitStreamVertex || op(w) == SpvOpEndStreamPrimitive)
         return VK_NOT_READY;
      if (op(w) == SpvOpCapability && words(w) == 2 && w[1] == SpvCapabilityTransformFeedback)
         return VK_NOT_READY;
   }
   if (entries != 1 || !mode || !annotation || mode > annotation)
      return VK_NOT_READY;

   const uint32_t *builtin = position(&shader, SpvStorageClassOutput);
   uint32_t output = 0;
   if (builtin && varying_type(&shader, variable(&shader, builtin[1], SpvStorageClassOutput), false, true)) {
      output = builtin[1];
   } else {
      for (const uint32_t *id = shader.interfaces; id < shader.interfaces_end && !output; ++id) {
         const uint32_t *var = variable(&shader, *id, SpvStorageClassOutput);
         const uint32_t *pointer = var ? type_decl(&shader, var[1]) : NULL;
         if (!pointer || op(pointer) != SpvOpTypePointer || words(pointer) != 4)
            continue;
         const uint32_t *block = type_decl(&shader, pointer[3]);
         if (!block || op(block) != SpvOpTypeStruct)
            continue;
         for (const uint32_t *w = annotation; w < shader.end; w += words(w)) {
            if (op(w) == SpvOpMemberDecorate && words(w) == 5 && w[1] == block[1] &&
                w[2] < words(block) - 2 && w[3] == SpvDecorationBuiltIn && w[4] == SpvBuiltInPosition) {
               const uint32_t *vector = type_decl(&shader, block[2 + w[2]]);
               const uint32_t *type = vector && op(vector) == SpvOpTypeVector && words(vector) == 4 &&
                   vector[3] == 4 ? type_decl(&shader, vector[2]) : NULL;
               if (!type || op(type) != SpvOpTypeFloat || words(type) != 3 || type[2] != 32)
                  return VK_NOT_READY;
               output = *id;
               member = w;
               break;
            }
         }
      }
   }
   if (!output || decoration(&shader, output, SpvDecorationXfbBuffer) ||
       decoration(&shader, output, SpvDecorationXfbStride) || decoration(&shader, output, SpvDecorationOffset))
      return VK_NOT_READY;
   if (member) {
      for (const uint32_t *w = annotation; w < shader.end; w += words(w)) {
         if (op(w) == SpvOpMemberDecorate && words(w) == 5 && w[1] == member[1] &&
             w[3] == SpvDecorationOffset)
            return VK_NOT_READY;
      }
   }

   const uint32_t capability[] = { (2u << 16) | SpvOpCapability, SpvCapabilityTransformFeedback };
   const uint32_t execution[] = { (3u << 16) | SpvOpExecutionMode, shader.entry, SpvExecutionModeXfb };
   const uint32_t binding[] = {
      (4u << 16) | SpvOpDecorate, output, SpvDecorationXfbBuffer, 0,
      (4u << 16) | SpvOpDecorate, output, SpvDecorationXfbStride, 16,
   };
   const uint32_t offset[] = { (4u << 16) | SpvOpDecorate, output, SpvDecorationOffset, 0 };
   const uint32_t member_offset[] = {
      (5u << 16) | SpvOpMemberDecorate, member ? member[1] : 0, member ? member[2] : 0,
      SpvDecorationOffset, 0,
   };
   const size_t extra = sizeof(capability) + sizeof(execution) + sizeof(binding) +
                       (member ? sizeof(member_offset) : sizeof(offset));
   if (source->codeSize > SIZE_MAX - extra)
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   uint32_t *code = malloc(source->codeSize + extra);
   if (!code)
      return VK_ERROR_OUT_OF_HOST_MEMORY;

   uint32_t *dst = code;
   for (const uint32_t *w = shader.code; w < shader.end; ++w) {
      if (w == shader.code + 5) {
         memcpy(dst, capability, sizeof(capability));
         dst += sizeof(capability) / sizeof(*dst);
      }
      if (w == mode) {
         memcpy(dst, execution, sizeof(execution));
         dst += sizeof(execution) / sizeof(*dst);
      }
      if (w == annotation) {
         memcpy(dst, binding, sizeof(binding));
         dst += sizeof(binding) / sizeof(*dst);
         const size_t size = member ? sizeof(member_offset) : sizeof(offset);
         memcpy(dst, member ? member_offset : offset, size);
         dst += size / sizeof(*dst);
      }
      *dst++ = *w;
   }
   *marked = (VkShaderModuleCreateInfo) {
      .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = source->codeSize + extra, .pCode = code,
   };
   return VK_SUCCESS;
}

VkResult
vn_xfb_duplicate_geometry_position(const VkShaderModuleCreateInfo *source,
                                   const char *entry, uint32_t location,
                                   uint32_t component_limit, VkShaderModuleCreateInfo *duplicated)
{
   struct xfb_shader shader = { 0 };
   if (!parse_shader(&shader, source, SpvExecutionModelGeometry, entry) || !shader.xfb)
      return VK_NOT_READY;

   const struct xfb_position_field field = position_field(&shader, SpvStorageClassOutput, false);
   if (!field.var || !can_add_position_varying(&shader, SpvStorageClassOutput, false,
                                               location, component_limit))
      return VK_NOT_READY;

   const uint32_t output = field.var[2];
   const uint32_t *buffer = decoration(&shader, output, SpvDecorationXfbBuffer);
   const uint32_t *stride = decoration(&shader, output, SpvDecorationXfbStride);
   const uint32_t *offset = decoration(&shader, output, SpvDecorationOffset);
   const uint32_t *index_type = NULL, *field_pointer = NULL;
   if (field.member) {
      if (offset)
         return VK_NOT_READY;
      for (const uint32_t *w = shader.code + 5; w < shader.end; w += words(w)) {
         if (op(w) == SpvOpMemberDecorate && words(w) == 5 && w[1] == field.member[1] &&
             w[2] == field.member[2] && w[3] == SpvDecorationOffset)
            offset = w;
         if (op(w) == SpvOpTypeInt && words(w) == 4 && w[2] == 32)
            index_type = w;
         if (op(w) == SpvOpTypePointer && words(w) == 4 && w[2] == SpvStorageClassOutput &&
             w[3] == field.vector[1])
            field_pointer = w;
      }
   }
   if (!buffer || !stride || !offset)
      return VK_NOT_READY;

   const uint32_t *entry_point = NULL, *annotation = NULL, *function = NULL;
   size_t emits = 0;
   for (const uint32_t *w = shader.code + 5; w < shader.end; w += words(w)) {
      switch (op(w)) {
      case SpvOpEntryPoint:
         if (entry_point || words(w) == UINT16_MAX)
            return VK_NOT_READY;
         entry_point = w;
         break;
      case SpvOpDecorate:
      case SpvOpMemberDecorate:
         if (!annotation)
            annotation = w;
         break;
      case SpvOpFunction:
         if (!function)
            function = w;
         break;
      case SpvOpEmitVertex:
         ++emits;
         break;
      case SpvOpEmitStreamVertex:
         return VK_NOT_READY;
      }
   }
   const size_t per_emit = field.member ? 12 : 7;
   const size_t overhead = field.member ? 12 + 4 * (!field_pointer + !index_type) : 9;
   const uint64_t ids = 1 + (field.member ? 1 + !field_pointer + !index_type : 0) + emits * (field.member ? 2 : 1);
   if (!entry_point || !annotation || !function || !emits || ids > UINT32_MAX - shader.code[3])
      return VK_NOT_READY;
   if (emits > (SIZE_MAX - source->codeSize) / (per_emit * sizeof(uint32_t)) ||
       SIZE_MAX - source->codeSize - emits * per_emit * sizeof(uint32_t) < overhead * sizeof(uint32_t))
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   const size_t size = source->codeSize + (overhead + emits * per_emit) * sizeof(uint32_t);
   uint32_t *code = malloc(size);
   if (!code)
      return VK_ERROR_OUT_OF_HOST_MEMORY;

   const uint32_t capture = shader.code[3];
   uint32_t next = capture + 1;
   uint32_t pointer = field.var[1], index = 0, integer = index_type ? index_type[1] : 0;
   if (field.member) {
      pointer = field_pointer ? field_pointer[1] : next++;
      index = next++;
      if (!integer)
         integer = next++;
   }
   memcpy(code, shader.code, 5 * sizeof(*code));
   code[3] = capture + ids;
   uint32_t *dst = code + 5;
   for (const uint32_t *w = shader.code + 5; w < shader.end; w += words(w)) {
      if (w == annotation) {
         const uint32_t loc[] = { (4u << 16) | SpvOpDecorate, capture, SpvDecorationLocation, location };
         memcpy(dst, loc, sizeof(loc));
         dst += 4;
      }
      if (w == function) {
         if (field.member) {
            if (!index_type) {
               const uint32_t type[] = { (4u << 16) | SpvOpTypeInt, integer, 32, 0 };
               memcpy(dst, type, sizeof(type));
               dst += 4;
            }
            if (!field_pointer) {
               const uint32_t type[] = { (4u << 16) | SpvOpTypePointer, pointer, SpvStorageClassOutput, field.vector[1] };
               memcpy(dst, type, sizeof(type));
               dst += 4;
            }
            const uint32_t member[] = { (4u << 16) | SpvOpConstant, integer, index, field.member[2] };
            memcpy(dst, member, sizeof(member));
            dst += 4;
         }
         const uint32_t decl[] = { (4u << 16) | SpvOpVariable, pointer, capture, SpvStorageClassOutput };
         memcpy(dst, decl, sizeof(decl));
         dst += 4;
      }
      if (op(w) == SpvOpEmitVertex) {
         /* Keep BuiltIn Position for rasterization. Capture the value just before the same emit. */
         uint32_t address = output;
         if (field.member) {
            address = next++;
            const uint32_t chain[] = { (5u << 16) | SpvOpAccessChain, pointer, address, output, index };
            memcpy(dst, chain, sizeof(chain));
            dst += 5;
         }
         const uint32_t value = next++;
         const uint32_t copy[] = {
            (4u << 16) | SpvOpLoad, field.vector[1], value, address,
            (3u << 16) | SpvOpStore, capture, value,
         };
         memcpy(dst, copy, sizeof(copy));
         dst += 7;
      }
      if (w == offset && field.member) {
         const uint32_t member_offset[] = { (4u << 16) | SpvOpDecorate, capture, SpvDecorationOffset, w[4] };
         memcpy(dst, member_offset, sizeof(member_offset));
         dst += 4;
         continue;
      }
      memcpy(dst, w, words(w) * sizeof(*w));
      if (w == buffer || w == stride || w == offset)
         dst[1] = capture;
      else if (w == entry_point)
         dst[0] += 1u << 16;
      dst += words(w);
      if (w == entry_point)
         *dst++ = capture;
   }
   *duplicated = (VkShaderModuleCreateInfo) {
      .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = size, .pCode = code,
   };
   return VK_SUCCESS;
}

static uint32_t
position_varying(const struct xfb_shader *shader)
{
   const uint32_t *builtin = position(shader, SpvStorageClassOutput);
   if (!builtin)
      return UINT32_MAX;

   /* The entry point finishes by copying a regular output to Position.
    * Require that copy at its only return so the two outputs agree.
    */
   bool main = false;
   size_t returns = 0;
   uint32_t varying = 0;
   const uint32_t *prev = NULL, *before_prev = NULL;
   for (const uint32_t *w = shader->code + 5; w < shader->end; w += words(w)) {
      if (op(w) == SpvOpFunction && words(w) >= 3)
         main = w[2] == shader->entry;
      if (op(w) == SpvOpFunctionEnd)
         main = false;
      if (main && op(w) == SpvOpReturn) {
         ++returns;
         if (prev && op(prev) == SpvOpStore && words(prev) == 3 && prev[1] == builtin[1] &&
             before_prev && op(before_prev) == SpvOpLoad && words(before_prev) == 4 &&
             before_prev[2] == prev[2])
            varying = before_prev[3];
      }
      before_prev = prev;
      prev = w;
   }
   if (returns != 1 || !varying)
      return UINT32_MAX;

   const uint32_t *var = variable(shader, varying, SpvStorageClassOutput);
   const uint32_t *loc = decoration(shader, varying, SpvDecorationLocation);
   if (!var || !loc || decoration(shader, varying, SpvDecorationComponent) ||
       !varying_type(shader, var, false, true))
      return UINT32_MAX;
   for (const uint32_t *id = shader->interfaces; id < shader->interfaces_end; ++id) {
      if (*id == varying)
         return loc[3];
   }
   return UINT32_MAX;
}

static bool
location_available(const struct xfb_shader *shader, uint32_t location)
{
   for (const uint32_t *id = shader->interfaces; id < shader->interfaces_end; ++id) {
      const uint32_t *var = variable(shader, *id, SpvStorageClassInput);
      if (!var || decoration(shader, *id, SpvDecorationBuiltIn))
         continue;
      const uint32_t *loc = decoration(shader, *id, SpvDecorationLocation);
      if (!loc || loc[3] == location || !varying_type(shader, var, true, false))
         return false;
   }
   return true;
}

bool
vn_tess_fragment_inputs_supported(const VkShaderModuleCreateInfo *fragment, const char *entry)
{
   struct xfb_shader shader = { 0 };
   if (!parse_shader(&shader, fragment, SpvExecutionModelFragment, entry))
      return false;

   /* The replay shader exports float4 at locations 0 and 1. Fixed-function
    * built-ins that depended on the original primitive are not rewritten. */
   for (const uint32_t *id = shader.interfaces; id < shader.interfaces_end; ++id) {
      const uint32_t *input = variable(&shader, *id, SpvStorageClassInput);
      if (!input)
         continue;
      const uint32_t *builtin = decoration(&shader, *id, SpvDecorationBuiltIn);
      if (builtin) {
         if (builtin[3] != SpvBuiltInFragCoord && builtin[3] != SpvBuiltInFrontFacing)
            return false;
      } else {
         const uint32_t *location = decoration(&shader, *id, SpvDecorationLocation);
         if (!location || location[3] > 1 || decoration(&shader, *id, SpvDecorationComponent) ||
             !varying_type(&shader, input, false, true))
            return false;
      }
   }
   return true;
}

VkResult
vn_xfb_link_position_input(const VkShaderModuleCreateInfo *geometry, const char *entry,
                           uint32_t location, VkShaderModuleCreateInfo *linked)
{
   struct xfb_shader gs = { 0 };
   if (!parse_shader(&gs, geometry, SpvExecutionModelGeometry, entry) || !gs.xfb)
      return VK_NOT_READY;
   const uint32_t *builtin = position(&gs, SpvStorageClassInput);
   if (!builtin || !varying_type(&gs, variable(&gs, builtin[1], SpvStorageClassInput), true, true) ||
       !location_available(&gs, location))
      return VK_NOT_READY;

   uint32_t *code = malloc(geometry->codeSize);
   if (!code)
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   memcpy(code, geometry->pCode, geometry->codeSize);
   code[builtin - gs.code + 2] = SpvDecorationLocation;
   code[builtin - gs.code + 3] = location;
   *linked = *geometry;
   linked->pCode = code;
   return VK_SUCCESS;
}

struct varying_insertion {
   const uint32_t *entry;
   const uint32_t *annotation;
   const uint32_t *function;
};

static bool
find_varying_insertion(const struct xfb_shader *shader, struct varying_insertion *points)
{
   for (const uint32_t *w = shader->code + 5; w < shader->end; w += words(w)) {
      switch (op(w)) {
      case SpvOpEntryPoint:
         if (points->entry || words(w) == UINT16_MAX)
            return false;
         points->entry = w;
         break;
      case SpvOpDecorate:
      case SpvOpMemberDecorate:
         if (!points->annotation)
            points->annotation = w;
         break;
      case SpvOpFunction:
         points->function = w;
         return points->entry && points->annotation;
      }
   }
   return false;
}

static VkResult
export_vertex_position(const struct xfb_shader *shader, const VkShaderModuleCreateInfo *source,
                       const struct xfb_position_field *field, uint32_t location,
                       VkShaderModuleCreateInfo *exported)
{
   struct varying_insertion points = { 0 };
   if (!find_varying_insertion(shader, &points))
      return VK_NOT_READY;
   const uint32_t position = field->var[2];
   uint32_t pointer = field->var[1], index = 0;
   uint32_t returns = 0;
   bool entry = false;
   for (const uint32_t *w = points.function; w < shader->end; w += words(w)) {
      if (op(w) == SpvOpFunction)
         entry = w[2] == shader->entry;
      returns += entry && op(w) == SpvOpReturn;
      if (field->member && (op(w) == SpvOpAccessChain || op(w) == SpvOpInBoundsAccessChain) &&
          words(w) == 5 && w[3] == position && literal(shader, w[4]) == field->member[2]) {
         pointer = w[1];
         index = w[4];
      }
   }
   if (!returns || (field->member && !index))
      return VK_NOT_READY;
   const uint32_t words_per_return = index ? 12 : 7;
   const uint32_t ids_per_return = index ? 2 : 1;
   if (SIZE_MAX - source->codeSize < 9 * sizeof(uint32_t) ||
       returns > (SIZE_MAX - source->codeSize - 9 * sizeof(uint32_t)) / (words_per_return * sizeof(uint32_t)) ||
       returns > (UINT32_MAX - 1 - shader->code[3]) / ids_per_return || shader->code[3] == UINT32_MAX)
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   const size_t size = source->codeSize + (9 + (size_t)returns * words_per_return) * sizeof(uint32_t);
   uint32_t *code = malloc(size);
   if (!code)
      return VK_ERROR_OUT_OF_HOST_MEMORY;

   const uint32_t alias = shader->code[3];
   uint32_t next = alias + 1;
   memcpy(code, shader->code, 5 * sizeof(*code));
   uint32_t *dst = code + 5;
   entry = false;
   for (const uint32_t *w = shader->code + 5; w < shader->end; w += words(w)) {
      if (op(w) == SpvOpFunction)
         entry = w[2] == shader->entry;
      if (w == points.annotation) {
         const uint32_t loc[] = { (4u << 16) | SpvOpDecorate, alias, SpvDecorationLocation, location };
         memcpy(dst, loc, sizeof(loc));
         dst += 4;
      } else if (w == points.function) {
         const uint32_t decl[] = { (4u << 16) | SpvOpVariable, pointer, alias, SpvStorageClassOutput };
         memcpy(dst, decl, sizeof(decl));
         dst += 4;
      }
      if (entry && op(w) == SpvOpReturn) {
         uint32_t source_pointer = position;
         if (index) {
            source_pointer = next++;
            const uint32_t access[] = { (5u << 16) | SpvOpAccessChain, pointer, source_pointer, position, index };
            memcpy(dst, access, sizeof(access));
            dst += 5;
         }
         const uint32_t value = next++;
         const uint32_t output[] = {
            (4u << 16) | SpvOpLoad, field->vector[1], value, source_pointer,
            (3u << 16) | SpvOpStore, alias, value,
         };
         memcpy(dst, output, sizeof(output));
         dst += 7;
      }
      memcpy(dst, w, words(w) * sizeof(*w));
      if (w == points.entry)
         dst[0] += 1u << 16;
      dst += words(w);
      if (w == points.entry)
         *dst++ = alias;
   }
   code[3] = next;
   *exported = *source;
   exported->codeSize = size;
   exported->pCode = code;
   return VK_SUCCESS;
}

static bool
position_access(const uint32_t *w, uint32_t block)
{
   return (op(w) == SpvOpAccessChain || op(w) == SpvOpInBoundsAccessChain) && words(w) >= 6 && w[3] == block;
}

static VkResult
link_geometry_position_member(const struct xfb_shader *shader, const VkShaderModuleCreateInfo *source,
                              const struct xfb_position_field *field, uint32_t location,
                              bool require_position_only, VkShaderModuleCreateInfo *linked)
{
   struct varying_insertion points = { 0 };
   if (!find_varying_insertion(shader, &points) || shader->code[3] > UINT32_MAX - 3)
      return VK_NOT_READY;
   const uint32_t block = field->var[2], member = field->member[2];
   bool uses_position = false, uses_other_members = false;
   for (const uint32_t *w = points.function; w < shader->end; w += words(w)) {
      if (position_access(w, block)) {
         const uint32_t index = literal(shader, w[5]);
         if (index == UINT32_MAX)
            return VK_NOT_READY;
         uses_position |= index == member;
         uses_other_members |= index != member;
      } else {
         /* The pass rewrites member accesses. A whole-block load or another
          * use of the block pointer must stay on the existing path. */
         for (unsigned i = 1; i < words(w); ++i) {
            if (w[i] == block)
               return VK_NOT_READY;
         }
      }
   }
   if (!uses_position || (require_position_only && uses_other_members))
      return VK_NOT_READY;
   if (SIZE_MAX - source->codeSize < 17 * sizeof(uint32_t))
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   uint32_t *code = malloc(source->codeSize + 17 * sizeof(uint32_t));
   if (!code)
      return VK_ERROR_OUT_OF_HOST_MEMORY;

   const uint32_t array = shader->code[3], pointer = array + 1, alias = array + 2;
   memcpy(code, shader->code, 5 * sizeof(*code));
   code[3] += 3;
   uint32_t *dst = code + 5;
   for (const uint32_t *w = shader->code + 5; w < shader->end; w += words(w)) {
      if (w == points.annotation) {
         const uint32_t loc[] = { (4u << 16) | SpvOpDecorate, alias, SpvDecorationLocation, location };
         memcpy(dst, loc, sizeof(loc));
         dst += 4;
      } else if (w == points.function) {
         const uint32_t decl[] = {
            (4u << 16) | SpvOpTypeArray, array, field->vector[1], field->array[3],
            (4u << 16) | SpvOpTypePointer, pointer, SpvStorageClassInput, array,
            (4u << 16) | SpvOpVariable, pointer, alias, SpvStorageClassInput,
         };
         memcpy(dst, decl, sizeof(decl));
         dst += 12;
      }
      if (w == points.entry) {
         if (uses_other_members) {
            memcpy(dst, w, words(w) * sizeof(*w));
            dst[0] += 1u << 16;
            dst += words(w);
         } else {
            for (const uint32_t *word = w; word < shader->interfaces_end; ++word) {
               if (word < shader->interfaces || *word != block)
                  *dst++ = *word;
            }
         }
         *dst++ = alias;
      } else if (position_access(w, block) && literal(shader, w[5]) == member) {
         memcpy(dst, w, 5 * sizeof(*w));
         dst[0] -= 1u << 16;
         dst[3] = alias;
         memcpy(dst + 5, w + 6, (words(w) - 6) * sizeof(*w));
         dst += words(w) - 1;
      } else {
         memcpy(dst, w, words(w) * sizeof(*w));
         dst += words(w);
      }
   }
   *linked = *source;
   linked->codeSize = (dst - code) * sizeof(*code);
   linked->pCode = code;
   return VK_SUCCESS;
}

static VkResult
bridge_geometry_position(const VkShaderModuleCreateInfo *vertex, const char *vertex_entry,
                         const VkShaderModuleCreateInfo *geometry, const char *geometry_entry,
                         const struct vn_xfb_geometry_limits *limits, bool require_position_only,
                         bool capture_position, VkShaderModuleCreateInfo *vertex_out,
                         VkShaderModuleCreateInfo *geometry_out, uint32_t *position_location)
{
   struct xfb_shader vs = { 0 }, gs = { 0 };
   if (!parse_shader(&vs, vertex, SpvExecutionModelVertex, vertex_entry) ||
       !parse_shader(&gs, geometry, SpvExecutionModelGeometry, geometry_entry) || !gs.xfb)
      return VK_NOT_READY;
   const struct xfb_position_field output = position_field(&vs, SpvStorageClassOutput, false);
   const struct xfb_position_field input = position_field(&gs, SpvStorageClassInput, true);
   if (!output.var || !input.var)
      return VK_NOT_READY;
   uint32_t vertices = 0;
   for (const uint32_t *w = gs.code + 5; w < gs.end; w += words(w)) {
      if (op(w) == SpvOpExecutionMode && words(w) == 4 && w[1] == gs.entry && w[2] == SpvExecutionModeOutputVertices)
         vertices = w[3];
   }
   if (!vertices)
      return VK_NOT_READY;
   const uint32_t total_per_vertex = limits->geometry_total_output / vertices;
   const uint32_t output_components = limits->geometry_output < total_per_vertex ?
      limits->geometry_output : total_per_vertex;
   for (uint32_t location = 0; location < limits->vertex_output / 4 && location < limits->geometry_input / 4;
        ++location) {
      if (!can_add_position_varying(&vs, SpvStorageClassOutput, false, location, limits->vertex_output) ||
          !can_add_position_varying(&gs, SpvStorageClassInput, true, location, limits->geometry_input) ||
          (capture_position && !can_add_position_varying(&gs, SpvStorageClassOutput, false, location, output_components)))
         continue;
      VkShaderModuleCreateInfo linked;
      VkResult result = input.member ?
         link_geometry_position_member(&gs, geometry, &input, location, require_position_only, &linked) :
         vn_xfb_link_position_input(geometry, geometry_entry, location, &linked);
      if (result != VK_SUCCESS)
         return result;
      if (capture_position) {
         result = vn_xfb_duplicate_geometry_position(&linked, geometry_entry, location, output_components, geometry_out);
         free((void *)linked.pCode);
         if (result != VK_SUCCESS)
            return result;
      } else {
         *geometry_out = linked;
      }
      result = export_vertex_position(&vs, vertex, &output, location, vertex_out);
      if (result != VK_SUCCESS) {
         free((void *)geometry_out->pCode);
         *geometry_out = (VkShaderModuleCreateInfo) { 0 };
         return result;
      }
      *position_location = location;
      return VK_SUCCESS;
   }
   return VK_NOT_READY;
}

VkResult
vn_xfb_bridge_ordinary_geometry(const VkShaderModuleCreateInfo *vertex, const char *vertex_entry,
                                const VkShaderModuleCreateInfo *geometry, const char *geometry_entry,
                                const struct vn_xfb_geometry_limits *limits, bool require_position_only,
                                VkShaderModuleCreateInfo *vertex_out, VkShaderModuleCreateInfo *geometry_out,
                                uint32_t *position_location)
{
   return bridge_geometry_position(vertex, vertex_entry, geometry, geometry_entry, limits,
                                    require_position_only, true, vertex_out, geometry_out, position_location);
}

VkResult
vn_xfb_bridge_geometry_input(const VkShaderModuleCreateInfo *vertex, const char *vertex_entry,
                             const VkShaderModuleCreateInfo *geometry, const char *geometry_entry,
                             const struct vn_xfb_geometry_limits *limits,
                             VkShaderModuleCreateInfo *vertex_out, VkShaderModuleCreateInfo *geometry_out,
                             uint32_t *position_location)
{
   return bridge_geometry_position(vertex, vertex_entry, geometry, geometry_entry, limits,
                                    false, false, vertex_out, geometry_out, position_location);
}

VkResult
vn_xfb_link_position(const VkShaderModuleCreateInfo *producer,
                     VkShaderStageFlagBits producer_stage, const char *producer_entry,
                     const VkShaderModuleCreateInfo *geometry, const char *geometry_entry,
                     uint32_t location_limit, VkShaderModuleCreateInfo *linked, uint32_t *location)
{
   struct xfb_shader vs = { 0 };
   const SpvExecutionModel model = producer_stage == VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT ?
      SpvExecutionModelTessellationEvaluation : SpvExecutionModelVertex;
   if (!parse_shader(&vs, producer, model, producer_entry))
      return VK_NOT_READY;
   const uint32_t loc = position_varying(&vs);
   if (loc >= location_limit)
      return VK_NOT_READY;
   const VkResult result = vn_xfb_link_position_input(geometry, geometry_entry, loc, linked);
   if (result == VK_SUCCESS)
      *location = loc;
   return result;
}

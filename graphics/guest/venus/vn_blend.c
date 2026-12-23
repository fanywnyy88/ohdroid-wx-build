/* SPDX-License-Identifier: MIT */
#include "vn_blend.h"

#include "compiler/spirv/GLSL.std.450.h"
#include "compiler/spirv/spirv.h"

static const char glsl450[] = "GLSL.std.450";
static const char tile_extension[] = "SPV_EXT_shader_tile_image";

struct blend_outputs {
   uint32_t color[2];
   uint32_t entry;
   uint32_t value_type;
   uint32_t scalar_type;
   uint32_t output_pointer;
   uint32_t private_pointer;
   uint32_t plane_type;
   uint32_t plane_pointer;
   uint32_t components;
   uint32_t glsl;
   size_t returns;
};

static bool
is_source_one(VkBlendFactor factor)
{
   return factor >= VK_BLEND_FACTOR_SRC1_COLOR &&
          factor <= VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA;
}

bool
vn_blend_uses_source_one(const VkPipelineColorBlendAttachmentState *state)
{
   return state->blendEnable &&
          (is_source_one(state->srcColorBlendFactor) ||
           is_source_one(state->dstColorBlendFactor) ||
           is_source_one(state->srcAlphaBlendFactor) ||
           is_source_one(state->dstAlphaBlendFactor));
}

static bool
is_local_factor(VkBlendFactor factor)
{
   return (factor >= VK_BLEND_FACTOR_ZERO && factor <= VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR) ||
          factor == VK_BLEND_FACTOR_SRC_ALPHA || factor == VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA ||
          is_source_one(factor);
}

static bool
supports_blend_op(VkBlendOp op)
{
   return op == VK_BLEND_OP_ADD || op == VK_BLEND_OP_SUBTRACT || op == VK_BLEND_OP_REVERSE_SUBTRACT;
}

static bool
find_outputs(const uint32_t *words, size_t count, const char *entry_name,
             struct blend_outputs *out)
{
   if (count < 5 || words[0] != SpvMagicNumber)
      return false;

   uint32_t outputs[2], num_outputs = 0;
   for (size_t i = 5; i < count;) {
      const uint32_t len = words[i] >> 16;
      const uint32_t op = words[i] & 0xffff;
      const uint32_t *w = words + i;
      if (!len || len > count - i)
         return false;
      if (op == SpvOpEntryPoint) {
         if (len < 4 || out->entry || w[1] != SpvExecutionModelFragment)
            return false;
         const size_t max_name = (len - 3) * sizeof(uint32_t);
         const char *name = (const char *)(w + 3);
         if (!memchr(name, 0, max_name) || strcmp(name, entry_name))
            return false;
         out->entry = w[2];
      } else if (op == SpvOpVariable && len >= 4 && w[3] == SpvStorageClassOutput) {
         if (len != 4 || num_outputs == 2 ||
             (out->output_pointer && out->output_pointer != w[1]))
            return false;
         out->output_pointer = w[1];
         outputs[num_outputs++] = w[2];
      } else if (op == SpvOpExtInstImport &&
                 len == 2 + DIV_ROUND_UP(sizeof(glsl450), sizeof(uint32_t)) &&
                 !memcmp(w + 2, glsl450, sizeof(glsl450))) {
         out->glsl = w[1];
      } else if (op == SpvOpReturn) {
         out->returns++;
      }
      i += len;
   }

   if (num_outputs != 2 || !out->entry || !out->returns)
      return false;

   uint32_t location[2] = { UINT32_MAX, UINT32_MAX }, index[2] = { 0, 0 };
   for (size_t i = 5; i < count; i += words[i] >> 16) {
      const uint32_t *w = words + i;
      const uint32_t len = w[0] >> 16, op = w[0] & 0xffff;
      if (op == SpvOpDecorate && len >= 3) {
         for (unsigned j = 0; j < 2; j++) {
            if (w[1] != outputs[j])
               continue;
            if (len == 4 && w[2] == SpvDecorationLocation)
               location[j] = w[3];
            else if (len == 4 && w[2] == SpvDecorationIndex)
               index[j] = w[3];
            else
               return false;
         }
      } else if (op == SpvOpTypePointer && len == 4 && w[1] == out->output_pointer) {
         out->value_type = w[3];
      } else if ((op == SpvOpAccessChain || op == SpvOpInBoundsAccessChain ||
                  op == SpvOpPtrAccessChain || op == SpvOpInBoundsPtrAccessChain) &&
                 len >= 4 && (w[3] == outputs[0] || w[3] == outputs[1])) {
         return false;
      }
   }

   if (location[0] || location[1] || index[0] > 1 || index[1] > 1 || index[0] == index[1])
      return false;
   for (unsigned i = 0; i < 2; i++)
      out->color[index[i]] = outputs[i];
   for (size_t i = 5; i < count; i += words[i] >> 16) {
      const uint32_t *w = words + i;
      const uint32_t len = w[0] >> 16, op = w[0] & 0xffff;
      if (op == SpvOpTypeVector && len == 4 && w[1] == out->value_type &&
          w[3] >= 2 && w[3] <= 4) {
         out->scalar_type = w[2];
         out->components = w[3];
      } else if (op == SpvOpTypePointer && len == 4 &&
               w[2] == SpvStorageClassPrivate && w[3] == out->value_type)
         out->private_pointer = w[1];
   }
   bool float32 = false;
   for (size_t i = 5; i < count; i += words[i] >> 16) {
      const uint32_t *w = words + i;
      const uint32_t len = w[0] >> 16, op = w[0] & 0xffff;
      if (op == SpvOpTypeFloat && len == 3 &&
          w[1] == out->scalar_type && w[2] == 32)
         float32 = true;
      else if (op == SpvOpTypeVector && len == 4 && w[2] == out->scalar_type && w[3] == 4)
         out->plane_type = w[1];
      else if (op == SpvOpTypePointer && len == 4 && w[2] == SpvStorageClassOutput &&
               w[3] == out->plane_type)
         out->plane_pointer = w[1];
   }
   return float32;
}

struct spirv_writer {
   uint32_t *next;
   uint32_t id;
};

struct blend_tile {
   uint32_t type, pointer, variable;
};

static void
emit(struct spirv_writer *writer, SpvOp op, uint32_t count, const uint32_t *operands)
{
   *writer->next++ = ((count + 1) << 16) | op;
   memcpy(writer->next, operands, count * sizeof(*operands));
   writer->next += count;
}

#define EMIT(writer, op, ...) do { \
   const uint32_t values[] = { __VA_ARGS__ }; \
   emit(writer, op, ARRAY_SIZE(values), values); \
} while (0)

static uint32_t
factor_value(struct spirv_writer *writer, const struct blend_outputs *out,
             VkBlendFactor factor, unsigned channel, const uint32_t color[2][4],
             uint32_t zero, uint32_t one)
{
   if (factor == VK_BLEND_FACTOR_ZERO || factor == VK_BLEND_FACTOR_ONE)
      return factor == VK_BLEND_FACTOR_ONE ? one : zero;
   const unsigned source = is_source_one(factor);
   const unsigned alpha = factor == VK_BLEND_FACTOR_SRC_ALPHA ||
      factor == VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA ||
      factor == VK_BLEND_FACTOR_SRC1_ALPHA || factor == VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA;
   const uint32_t value = color[source][alpha ? 3 : channel];
   if (factor == VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR ||
       factor == VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA ||
       factor == VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR ||
       factor == VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA) {
      const uint32_t result = writer->id++;
      EMIT(writer, SpvOpFSub, out->scalar_type, result, one, value);
      return result;
   }
   return value;
}

static void
emit_colors(struct spirv_writer *writer, const struct blend_outputs *out,
            const VkPipelineColorBlendAttachmentState *blend,
            const uint32_t planes[4], uint32_t zero, uint32_t one,
            uint32_t glsl, uint32_t zero_vec, uint32_t one_vec,
            const struct blend_tile *tile)
{
   uint32_t color[2][4];
   for (unsigned source = 0; source < 2; source++) {
      uint32_t value = writer->id++;
      EMIT(writer, SpvOpLoad, out->value_type, value, out->color[source]);
      if (glsl) {
         const uint32_t clamped = writer->id++;
         EMIT(writer, SpvOpExtInst, out->value_type, clamped, glsl, GLSLstd450NClamp,
              value, zero_vec, one_vec);
         value = clamped;
      }
      for (unsigned c = 0; c < out->components; c++) {
         color[source][c] = writer->id++;
         EMIT(writer, SpvOpCompositeExtract, out->scalar_type, color[source][c], value, c);
      }
      /* Unwritten components are unspecified Vulkan blend inputs. */
      for (unsigned c = out->components; c < 4; c++)
         color[source][c] = zero;
   }
   uint32_t destination = 0;
   if (tile->variable) {
      const uint32_t image = writer->id++;
      destination = writer->id++;
      EMIT(writer, SpvOpLoad, tile->type, image, tile->variable);
      EMIT(writer, SpvOpColorAttachmentReadEXT, out->plane_type, destination, image);
   }
   uint32_t result[4];
   for (unsigned c = 0; c < 4; c++) {
      const VkBlendFactor src = c == 3 ? blend->srcAlphaBlendFactor : blend->srcColorBlendFactor;
      const VkBlendFactor dst = c == 3 ? blend->dstAlphaBlendFactor : blend->dstColorBlendFactor;
      const uint32_t sf = factor_value(writer, out, src, c, color, zero, one);
      const uint32_t df = factor_value(writer, out, dst, c, color, zero, one);
      const uint32_t weighted = writer->id++;
      EMIT(writer, SpvOpFMul, out->scalar_type, weighted, color[0][c], sf);
      if (tile->variable) {
         const uint32_t previous = writer->id++, weighted_dest = writer->id++;
         result[c] = writer->id++;
         EMIT(writer, SpvOpCompositeExtract, out->scalar_type, previous, destination, c);
         EMIT(writer, SpvOpFMul, out->scalar_type, weighted_dest, previous, df);
         const VkBlendOp op = c == 3 ? blend->alphaBlendOp : blend->colorBlendOp;
         const bool reverse = op == VK_BLEND_OP_REVERSE_SUBTRACT;
         EMIT(writer, op == VK_BLEND_OP_ADD ? SpvOpFAdd : SpvOpFSub, out->scalar_type, result[c],
              reverse ? weighted_dest : weighted, reverse ? weighted : weighted_dest);
      } else {
         const uint32_t pixel = writer->id++;
         EMIT(writer, SpvOpCompositeConstruct, out->plane_type, pixel, weighted, zero, zero, df);
         EMIT(writer, SpvOpStore, planes[c], pixel);
      }
   }
   if (tile->variable) {
      const uint32_t pixel = writer->id++;
      EMIT(writer, SpvOpCompositeConstruct, out->plane_type, pixel,
           result[0], result[1], result[2], result[3]);
      EMIT(writer, SpvOpStore, planes[0], pixel);
   }
}

VkResult
vn_blend_lower_fragment(const uint32_t *words, size_t count, const char *entry_name,
                        const VkPipelineColorBlendAttachmentState *blend,
                        bool unorm, bool tile_read,
                        VkShaderModuleCreateInfo *lowered)
{
   struct blend_outputs out = { 0 };
   if (!supports_blend_op(blend->colorBlendOp) || !supports_blend_op(blend->alphaBlendOp) ||
       !is_local_factor(blend->srcColorBlendFactor) || !is_local_factor(blend->dstColorBlendFactor) ||
       !is_local_factor(blend->srcAlphaBlendFactor) || !is_local_factor(blend->dstAlphaBlendFactor) ||
       !find_outputs(words, count, entry_name, &out))
      return VK_ERROR_FEATURE_NOT_PRESENT;

   /* Bound the decorations, constants, and instructions inserted before each return. */
   enum { GLOBAL_WORDS = 144, GLOBAL_IDS = 16, RETURN_WORDS = 240, RETURN_IDS = 44 };
   if (out.returns > (UINT32_MAX - GLOBAL_IDS) / RETURN_IDS ||
       words[3] > UINT32_MAX - GLOBAL_IDS - RETURN_IDS * out.returns ||
       out.returns > (SIZE_MAX / sizeof(uint32_t) - GLOBAL_WORDS) / RETURN_WORDS ||
       count > SIZE_MAX / sizeof(uint32_t) - GLOBAL_WORDS - RETURN_WORDS * out.returns)
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   uint32_t *result = malloc((count + GLOBAL_WORDS + RETURN_WORDS * out.returns) * sizeof(*result));
   if (!result)
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   memcpy(result, words, 5 * sizeof(*result));

   struct spirv_writer writer = { .next = result + 5, .id = words[3] };
   const bool add_pointer = !out.private_pointer;
   if (add_pointer)
      out.private_pointer = writer.id++;
   const bool add_plane_type = !out.plane_type;
   if (add_plane_type)
      out.plane_type = writer.id++;
   const bool add_plane_pointer = !out.plane_pointer;
   if (add_plane_pointer)
      out.plane_pointer = writer.id++;
   const uint32_t zero = writer.id++, one = writer.id++;
   const uint32_t glsl = unorm ? (out.glsl ? out.glsl : writer.id++) : 0;
   const uint32_t zero_vec = unorm ? writer.id++ : 0;
   const uint32_t one_vec = unorm ? writer.id++ : 0;
   struct blend_tile tile = {0};
   if (tile_read)
      tile = (struct blend_tile){ .type = writer.id++, .pointer = writer.id++, .variable = writer.id++ };
   const unsigned plane_count = tile_read ? 1 : 4;
   uint32_t planes[4];
   for (unsigned c = 0; c < plane_count; c++)
      planes[c] = writer.id++;

   bool annotated = false, globals = false, in_entry = false, tile_enabled = false;
   for (size_t i = 5; i < count; i += words[i] >> 16) {
      const uint32_t *w = words + i;
      const uint32_t len = w[0] >> 16, op = w[0] & 0xffff;
      if (tile_read && !tile_enabled && op != SpvOpCapability) {
         EMIT(&writer, SpvOpCapability, SpvCapabilityTileImageColorReadAccessEXT);
         uint32_t name[DIV_ROUND_UP(sizeof(tile_extension), sizeof(uint32_t))] = {0};
         memcpy(name, tile_extension, sizeof(tile_extension));
         emit(&writer, SpvOpExtension, ARRAY_SIZE(name), name);
         tile_enabled = true;
      }
      if (glsl && !out.glsl && op == SpvOpMemoryModel) {
         const size_t name_words = DIV_ROUND_UP(sizeof(glsl450), sizeof(uint32_t));
         *writer.next++ = ((2 + name_words) << 16) | SpvOpExtInstImport;
         *writer.next++ = glsl;
         memset(writer.next, 0, name_words * sizeof(uint32_t));
         memcpy(writer.next, glsl450, sizeof(glsl450));
         writer.next += name_words;
      }
      if (op == SpvOpEntryPoint) {
         uint32_t *start = writer.next;
         const unsigned name_words = strlen(entry_name) / sizeof(uint32_t) + 1;
         memcpy(writer.next, w, (3 + name_words) * sizeof(*w));
         writer.next += 3 + name_words;
         for (unsigned j = 3 + name_words; j < len; j++)
            if (words[1] >= 0x00010400 || (w[j] != out.color[0] && w[j] != out.color[1]))
               *writer.next++ = w[j];
         if (tile_read && words[1] >= 0x00010400)
            *writer.next++ = tile.variable;
         memcpy(writer.next, planes, plane_count * sizeof(*planes));
         writer.next += plane_count;
         *start = ((uint32_t)(writer.next - start) << 16) | op;
         continue;
      }
      if (op == SpvOpDecorate) {
         if (!annotated) {
            for (unsigned c = 0; c < plane_count; c++)
               EMIT(&writer, SpvOpDecorate, planes[c], SpvDecorationLocation, c);
            if (tile_read)
               EMIT(&writer, SpvOpDecorate, tile.variable, SpvDecorationLocation, 0);
            annotated = true;
         }
         if (w[1] == out.color[0] || w[1] == out.color[1])
            continue;
      }
      if (op == SpvOpVariable && (w[2] == out.color[0] || w[2] == out.color[1]))
         continue;
      if (op == SpvOpFunction) {
         in_entry = w[2] == out.entry;
         if (!globals) {
            if (add_pointer)
               EMIT(&writer, SpvOpTypePointer, out.private_pointer, SpvStorageClassPrivate, out.value_type);
            if (add_plane_type)
               EMIT(&writer, SpvOpTypeVector, out.plane_type, out.scalar_type, 4);
            if (add_plane_pointer)
               EMIT(&writer, SpvOpTypePointer, out.plane_pointer, SpvStorageClassOutput, out.plane_type);
            if (tile_read) {
               EMIT(&writer, SpvOpTypeImage, tile.type, out.scalar_type, SpvDimTileImageDataEXT,
                    0, 0, 0, 2, SpvImageFormatUnknown);
               EMIT(&writer, SpvOpTypePointer, tile.pointer, SpvStorageClassTileImageEXT, tile.type);
               EMIT(&writer, SpvOpVariable, tile.pointer, tile.variable, SpvStorageClassTileImageEXT);
            }
            EMIT(&writer, SpvOpConstant, out.scalar_type, zero, 0);
            EMIT(&writer, SpvOpConstant, out.scalar_type, one, 0x3f800000);
            if (unorm) {
               const uint32_t zeros[] = {out.value_type, zero_vec, zero, zero, zero, zero};
               const uint32_t ones[] = {out.value_type, one_vec, one, one, one, one};
               emit(&writer, SpvOpConstantComposite, 2 + out.components, zeros);
               emit(&writer, SpvOpConstantComposite, 2 + out.components, ones);
            }
            for (unsigned source = 0; source < 2; source++)
               EMIT(&writer, SpvOpVariable, out.private_pointer, out.color[source], SpvStorageClassPrivate);
            for (unsigned c = 0; c < plane_count; c++)
               EMIT(&writer, SpvOpVariable, out.plane_pointer, planes[c], SpvStorageClassOutput);
            globals = true;
         }
      }
      if (op == SpvOpReturn && in_entry)
         emit_colors(&writer, &out, blend, planes, zero, one, glsl, zero_vec, one_vec, &tile);
      memcpy(writer.next, w, len * sizeof(*w));
      writer.next += len;
   }
   result[3] = writer.id;
   *lowered = (VkShaderModuleCreateInfo) {
      .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
      .codeSize = (writer.next - result) * sizeof(*result),
      .pCode = result,
   };
   return VK_SUCCESS;
}

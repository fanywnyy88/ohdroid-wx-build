/* SPDX-License-Identifier: MIT */
#include "vn_logic_op.h"

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include "compiler/spirv/GLSL.std.450.h"
#include "compiler/spirv/spirv.h"

static const char tile_extension[] = "SPV_EXT_shader_tile_image";
static const char glsl450[] = "GLSL.std.450";

struct fragment {
   uint32_t entry, color, color_pointer, color_type, scalar, glsl;
   uint32_t uint_type, uint_vec;
   size_t returns, extension, memory_model, types, functions;
};

static bool
literal_is(const uint32_t *literal, size_t words, const char *str)
{
   return strlen(str) < words * sizeof(uint32_t) &&
          !memcmp(literal, str, strlen(str) + 1);
}

static bool
find_fragment(const uint32_t *words, size_t count, const char *name,
              bool unorm, struct fragment *frag)
{
   if (count < 5 || words[0] != SpvMagicNumber)
      return false;
   uint32_t function = 0;
   for (size_t i = 5; i < count;) {
      const uint32_t *w = words + i;
      const uint32_t len = *w >> 16, op = *w & 0xffff;
      if (!len || len > count - i)
         return false;
      if (op != SpvOpCapability && !frag->extension)
         frag->extension = i;
      if (op == SpvOpExtInstImport && len > 2 && literal_is(w + 2, len - 2, glsl450))
         frag->glsl = w[1];
      else if (op == SpvOpExtension && len > 1 && literal_is(w + 1, len - 1, tile_extension))
         return false;
      else if (op == SpvOpMemoryModel)
         frag->memory_model = i;
      else if (op == SpvOpEntryPoint) {
         if (len < 4 || frag->entry || w[1] != SpvExecutionModelFragment ||
             !literal_is(w + 3, len - 3, name) || len == UINT16_MAX)
            return false;
         frag->entry = w[2];
      } else if (op == SpvOpVariable && len >= 4 && w[3] == SpvStorageClassOutput) {
         if (frag->color)
            return false;
         frag->color_pointer = w[1];
         frag->color = w[2];
      } else if (op == SpvOpTypeInt && len == 4 && w[2] == 32 && w[3] == 0) {
         frag->uint_type = w[1];
      } else if (op == SpvOpFunction) {
         if (len != 5)
            return false;
         function = w[2];
         if (!frag->functions)
            frag->functions = i;
      } else if (op == SpvOpFunctionEnd) {
         function = 0;
      } else if (op == SpvOpReturn && function && function == frag->entry) {
         frag->returns++;
      }
      if (!frag->types && op >= SpvOpTypeVoid && op <= SpvOpTypeForwardPointer)
         frag->types = i;
      i += len;
   }

   if (!frag->color || !frag->entry || !frag->returns || !frag->memory_model ||
       !frag->types || !frag->functions)
      return false;
   bool location = false;
   for (size_t i = 5; i < frag->functions; i += words[i] >> 16) {
      const uint32_t *w = words + i;
      const uint32_t len = *w >> 16, op = *w & 0xffff;
      if (op == SpvOpTypePointer && len == 4 && w[1] == frag->color_pointer)
         frag->color_type = w[3];
      if (op == SpvOpTypeVector && len == 4 && w[2] == frag->uint_type && w[3] == 4)
         frag->uint_vec = w[1];
      if (op != SpvOpDecorate || len < 3 || w[1] != frag->color)
         continue;
      switch (w[2]) {
      case SpvDecorationLocation:
         if (len != 4 || w[3] != 0)
            return false;
         location = true;
         break;
      case SpvDecorationComponent:
      case SpvDecorationIndex:
         if (len != 4 || w[3] != 0)
            return false;
         break;
      case SpvDecorationBuiltIn:
      case SpvDecorationNonReadable:
         return false;
      default:
         break;
      }
   }
   if (!location || !frag->color_type)
      return false;

   for (size_t i = frag->types; i < frag->functions; i += words[i] >> 16) {
      const uint32_t *w = words + i;
      if (w[0] == (4u << 16 | SpvOpTypeVector) && w[1] == frag->color_type && w[3] == 4)
         frag->scalar = w[2];
   }
   if (!unorm)
      return frag->uint_type && frag->scalar == frag->uint_type;
   for (size_t i = frag->types; frag->scalar && i < frag->functions; i += words[i] >> 16) {
      const uint32_t *w = words + i;
      if (w[0] == (3u << 16 | SpvOpTypeFloat) && w[1] == frag->scalar && w[2] == 32)
         return true;
   }
   return false;
}

struct writer {
   uint32_t *next, *end;
   uint32_t id;
   bool overflow;
};

static void
emit(struct writer *w, SpvOp op, size_t len, const void *data)
{
   if ((size_t)(w->end - w->next) < len + 1) {
      w->overflow = true;
      return;
   }
   *w->next++ = (len + 1) << 16 | op;
   memcpy(w->next, data, len * sizeof(uint32_t));
   w->next += len;
}

#define EMIT(w, op, ...) do { \
   const uint32_t operands[] = { __VA_ARGS__ }; \
   emit(w, op, sizeof(operands) / sizeof(uint32_t), operands); \
} while (0)

static uint32_t
unary(struct writer *w, SpvOp op, uint32_t type, uint32_t a)
{
   uint32_t id = w->id++;
   EMIT(w, op, type, id, a);
   return id;
}

static uint32_t
binary(struct writer *w, SpvOp op, uint32_t type, uint32_t a, uint32_t b)
{
   uint32_t id = w->id++;
   EMIT(w, op, type, id, a, b);
   return id;
}

static uint32_t
splat(struct writer *w, uint32_t type, uint32_t component)
{
   uint32_t id = w->id++;
   EMIT(w, SpvOpConstantComposite, type, id, component, component, component, component);
   return id;
}

struct tile_ids {
   uint32_t image, pointer, var, zero, mask, min, max, scale, inverse;
};

static uint32_t
encode_unorm(struct writer *w, const struct fragment *f, const struct tile_ids *tile, uint32_t color)
{
   const uint32_t clamped = w->id++;
   EMIT(w, SpvOpExtInst, f->color_type, clamped, f->glsl, GLSLstd450NClamp, color, tile->min, tile->max);
   const uint32_t scaled = binary(w, SpvOpVectorTimesScalar, f->color_type, clamped, tile->scale);
   const uint32_t rounded = w->id++;
   EMIT(w, SpvOpExtInst, f->color_type, rounded, f->glsl, GLSLstd450RoundEven, scaled);
   return unary(w, SpvOpConvertFToU, f->uint_vec, rounded);
}

static uint32_t
bitwise(struct writer *w, VkLogicOp op, uint32_t type, uint32_t s, uint32_t d,
        const struct tile_ids *tile)
{
   if (op == VK_LOGIC_OP_CLEAR)
      return tile->zero;
   if (op == VK_LOGIC_OP_SET)
      return tile->mask;
   if (op == VK_LOGIC_OP_COPY)
      return s;
   if (op == VK_LOGIC_OP_NO_OP)
      return d;

   if (op == VK_LOGIC_OP_COPY_INVERTED || op == VK_LOGIC_OP_AND_INVERTED || op == VK_LOGIC_OP_OR_INVERTED)
      s = unary(w, SpvOpNot, type, s);
   if (op == VK_LOGIC_OP_INVERT || op == VK_LOGIC_OP_AND_REVERSE || op == VK_LOGIC_OP_OR_REVERSE)
      d = unary(w, SpvOpNot, type, d);
   if (op == VK_LOGIC_OP_COPY_INVERTED)
      return s;
   if (op == VK_LOGIC_OP_INVERT)
      return d;

   const SpvOp arithmetic =
      op == VK_LOGIC_OP_AND || op == VK_LOGIC_OP_AND_REVERSE ||
      op == VK_LOGIC_OP_AND_INVERTED || op == VK_LOGIC_OP_NAND ? SpvOpBitwiseAnd :
      op == VK_LOGIC_OP_XOR || op == VK_LOGIC_OP_EQUIVALENT ? SpvOpBitwiseXor : SpvOpBitwiseOr;
   uint32_t result = binary(w, arithmetic, type, s, d);
   if (op == VK_LOGIC_OP_NAND || op == VK_LOGIC_OP_NOR || op == VK_LOGIC_OP_EQUIVALENT)
      result = unary(w, SpvOpNot, type, result);
   return result;
}

static void
emit_result(struct writer *w, const struct fragment *f, const struct tile_ids *tile, VkLogicOp op, bool unorm)
{
   const uint32_t image = unary(w, SpvOpLoad, tile->image, tile->var);
   uint32_t dest = unary(w, SpvOpColorAttachmentReadEXT, f->color_type, image);
   uint32_t source = unary(w, SpvOpLoad, f->color_type, f->color);
   if (unorm) {
      source = encode_unorm(w, f, tile, source);
      dest = encode_unorm(w, f, tile, dest);
   }
   uint32_t result = bitwise(w, op, f->uint_vec, source, dest, tile);
   result = binary(w, SpvOpBitwiseAnd, f->uint_vec, result, tile->mask);
   if (unorm) {
      result = unary(w, SpvOpConvertUToF, f->color_type, result);
      result = binary(w, SpvOpVectorTimesScalar, f->color_type, result, tile->inverse);
   }
   EMIT(w, SpvOpStore, f->color, result);
}

VkResult
vn_logic_op_lower(const VkShaderModuleCreateInfo *code, const char *entry,
                  VkFormat format, VkLogicOp op, VkShaderModuleCreateInfo *lowered)
{
   const bool unorm = format == VK_FORMAT_R8G8B8A8_UNORM;
   if ((!unorm && format != VK_FORMAT_R8G8B8A8_UINT) || (unsigned)op > VK_LOGIC_OP_SET ||
       !code->pCode || code->codeSize % sizeof(uint32_t))
      return VK_ERROR_FEATURE_NOT_PRESENT;
   const uint32_t *original = code->pCode;
   const size_t count = code->codeSize / sizeof(uint32_t);
   struct fragment frag = { 0 };
   if (!find_fragment(original, count, entry, unorm, &frag))
      return VK_ERROR_FEATURE_NOT_PRESENT;

   /* Declarations and the epilogue have bounded sizes for four 32-bit lanes. */
   if (count > SIZE_MAX / 4 - 128 || frag.returns > (SIZE_MAX / 4 - count - 128) / 128 ||
       original[3] > UINT32_MAX - 32 || frag.returns > (UINT32_MAX - original[3] - 32) / 32)
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   const size_t capacity = count + 128 + 128 * frag.returns;
   uint32_t *out = malloc(capacity * sizeof(uint32_t));
   if (!out)
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   memcpy(out, original, 5 * sizeof(uint32_t));
   struct writer w = { .next = out + 5, .end = out + capacity, .id = original[3] };
   const bool new_glsl = unorm && !frag.glsl;
   if (new_glsl)
      frag.glsl = w.id++;
   struct tile_ids tile = { .image = w.id++, .pointer = w.id++, .var = w.id++ };

   uint32_t function = 0;
   for (size_t i = 5; i < count;) {
      const uint32_t *inst = original + i;
      const uint32_t len = *inst >> 16, opcode = *inst & 0xffff;
      if (i == frag.extension) {
         EMIT(&w, SpvOpCapability, SpvCapabilityTileImageColorReadAccessEXT);
         uint32_t encoded[(sizeof(tile_extension) + 3) / 4] = { 0 };
         memcpy(encoded, tile_extension, sizeof(tile_extension));
         emit(&w, SpvOpExtension, sizeof(encoded) / sizeof(uint32_t), encoded);
      }
      if (i == frag.memory_model && new_glsl) {
         uint32_t operands[1 + (sizeof(glsl450) + 3) / 4] = { frag.glsl };
         memcpy(operands + 1, glsl450, sizeof(glsl450));
         emit(&w, SpvOpExtInstImport, sizeof(operands) / sizeof(uint32_t), operands);
      }
      if (i == frag.types)
         EMIT(&w, SpvOpDecorate, tile.var, SpvDecorationLocation, 0);
      if (i == frag.functions) {
         if (!frag.uint_type) {
            frag.uint_type = w.id++;
            EMIT(&w, SpvOpTypeInt, frag.uint_type, 32, 0);
         }
         if (!frag.uint_vec) {
            frag.uint_vec = w.id++;
            EMIT(&w, SpvOpTypeVector, frag.uint_vec, frag.uint_type, 4);
         }
         EMIT(&w, SpvOpTypeImage, tile.image, frag.scalar, SpvDimTileImageDataEXT,
              0, 0, 0, 2, SpvImageFormatUnknown);
         EMIT(&w, SpvOpTypePointer, tile.pointer, SpvStorageClassTileImageEXT, tile.image);
         EMIT(&w, SpvOpVariable, tile.pointer, tile.var, SpvStorageClassTileImageEXT);
         const uint32_t zero = w.id++, mask = w.id++;
         EMIT(&w, SpvOpConstant, frag.uint_type, zero, 0);
         EMIT(&w, SpvOpConstant, frag.uint_type, mask, 255);
         tile.zero = splat(&w, frag.uint_vec, zero);
         tile.mask = splat(&w, frag.uint_vec, mask);
         if (unorm) {
            const uint32_t fzero = w.id++, fone = w.id++;
            tile.scale = w.id++;
            tile.inverse = w.id++;
            EMIT(&w, SpvOpConstant, frag.scalar, fzero, 0x00000000);
            EMIT(&w, SpvOpConstant, frag.scalar, fone, 0x3f800000);
            EMIT(&w, SpvOpConstant, frag.scalar, tile.scale, 0x437f0000); /* 255.0 */
            EMIT(&w, SpvOpConstant, frag.scalar, tile.inverse, 0x3b808081); /* 1.0 / 255.0 */
            tile.min = splat(&w, frag.color_type, fzero);
            tile.max = splat(&w, frag.color_type, fone);
         }
      }
      if (opcode == SpvOpFunction)
         function = inst[2];
      else if (opcode == SpvOpFunctionEnd)
         function = 0;
      else if (opcode == SpvOpReturn && function == frag.entry)
         emit_result(&w, &frag, &tile, op, unorm);

      /* Starting with SPIR-V 1.4 the interface lists tile-image globals. */
      const bool append = opcode == SpvOpEntryPoint && original[1] >= 0x00010400;
      if ((size_t)(w.end - w.next) < len + append) {
         w.overflow = true;
         break;
      }
      memcpy(w.next, inst, len * sizeof(uint32_t));
      if (append) {
         w.next[0] += 1u << 16;
         w.next[len] = tile.var;
      }
      w.next += len + append;
      i += len;
   }
   if (w.overflow) {
      free(out);
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   }
   out[3] = w.id;
   *lowered = (VkShaderModuleCreateInfo) { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
      .codeSize = (w.next - out) * sizeof(uint32_t), .pCode = out };
   return VK_SUCCESS;
}

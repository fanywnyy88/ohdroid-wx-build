/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <cmath>
#include <cstdio>
#include <initializer_list>
#include "../graphics/venus/vn_tess_domain.h"
#include "tessellator.hpp"

static bool emit(const vn_tess_domain_patch &patch)
{
    CHWTessellator tessellator;
    const PIPE_TESSELLATOR_PARTITIONING spacing[] = {
        PIPE_TESSELLATOR_PARTITIONING_FRACTIONAL_ODD,
        PIPE_TESSELLATOR_PARTITIONING_FRACTIONAL_EVEN,
        PIPE_TESSELLATOR_PARTITIONING_INTEGER,
    };
    // Mesa's triangle orientation is adjusted below in the index stream.
    const auto output = patch.flags & VN_TESS_OUTPUT_POINTS ? PIPE_TESSELLATOR_OUTPUT_POINT :
                        patch.domain == VN_TESS_ISOLINE ? PIPE_TESSELLATOR_OUTPUT_LINE :
                        PIPE_TESSELLATOR_OUTPUT_TRIANGLE_CW;
    tessellator.Init(spacing[patch.flags & 3], output);
    const float *outer = patch.outer;
    const float *inner = patch.inner;
    switch (patch.domain) {
    case VN_TESS_TRIANGLE:
        tessellator.TessellateTriDomain(outer[0], outer[1], outer[2], inner[0]);
        break;
    case VN_TESS_QUAD:
        tessellator.TessellateQuadDomain(outer[0], outer[1], outer[2], outer[3], inner[0], inner[1]);
        break;
    case VN_TESS_ISOLINE:
        tessellator.TessellateIsoLineDomain(outer[0], outer[1]);
        break;
    }
    const vn_tess_domain_counts counts = {
        static_cast<uint32_t>(tessellator.GetPointCount()),
        static_cast<uint32_t>(tessellator.GetIndexCount()),
    };
    if (counts.points > VN_TESS_MAX_DOMAIN_POINTS || counts.indices > VN_TESS_MAX_DOMAIN_INDICES ||
        fwrite(&patch, sizeof(patch), 1, stdout) != 1 || fwrite(&counts, sizeof(counts), 1, stdout) != 1)
        return false;
    for (uint32_t i = 0; i < counts.points; i++) {
        const auto source = tessellator.GetPoints()[i];
        const vn_tess_domain_point point = {static_cast<uint32_t>(source.u * 65536.0f),
                                            static_cast<uint32_t>(source.v * 65536.0f)};
        if (fwrite(&point, sizeof(point), 1, stdout) != 1)
            return false;
    }
    for (uint32_t i = 0; i < counts.indices; i++) {
        uint32_t source = i;
        if (output == PIPE_TESSELLATOR_OUTPUT_TRIANGLE_CW && (patch.flags & VN_TESS_FLIP_WINDING)) {
            const uint32_t corner = i % 3;
            if (corner)
                source = i - corner + 3 - corner;
        }
        const auto index = static_cast<uint32_t>(tessellator.GetIndices()[source]);
        if (index >= counts.points || fwrite(&index, sizeof(index), 1, stdout) != 1)
            return false;
    }
    return true;
}

int main()
{
    const float factors[][6] = {
        {1, 1, 1, 1, 1, 1}, {2, 2, 2, 2, 2, 2}, {4, 4, 4, 4, 4, 4},
        {3, 7, 4, 2, 4, 6}, {2.25f, 7.5f, 5.5f, 4.75f, 2.25f, 9.25f},
        {31.125f, 13.75f, 39.5f, 1, 62.5f, 56.75f},
        {63, 63, 63, 63, 63, 63}, {64, 64, 64, 64, 64, 64},
        {INFINITY, 64, 64, 64, 64, 64}, {4, 4, 4, 4, NAN, 1},
        {0, 4, 4, 4, 4, 4}, {4, NAN, 4, 4, 4, 4},
    };
    for (uint32_t domain = VN_TESS_TRIANGLE; domain <= VN_TESS_ISOLINE; domain++)
        for (uint32_t spacing = VN_TESS_FRACTIONAL_ODD; spacing <= VN_TESS_INTEGER; spacing++)
            for (const auto &f : factors)
                for (const uint32_t mode : {0u, uint32_t(VN_TESS_OUTPUT_POINTS), uint32_t(VN_TESS_FLIP_WINDING)}) {
                    if (mode == VN_TESS_FLIP_WINDING && domain == VN_TESS_ISOLINE)
                        continue;
                    const vn_tess_domain_patch patch = {{f[0], f[1], f[2], f[3]}, {f[4], f[5]}, domain, spacing | mode};
                    if (!emit(patch))
                        return 1;
                }
    return fflush(stdout) != 0;
}

/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <cstdint>
#include <cstdio>
#include "tessellator.hpp"

int main()
{
    CHWTessellator domain;
    domain.Init(PIPE_TESSELLATOR_PARTITIONING_INTEGER, PIPE_TESSELLATOR_OUTPUT_TRIANGLE_CW);
    domain.TessellateTriDomain(4.0f, 4.0f, 4.0f, 4.0f);
    if (domain.GetPointCount() != 19 || domain.GetIndexCount() != 72)
        return 1;

    for (int i = 0; i < domain.GetPointCount(); i++) {
        const DOMAIN_POINT p = domain.GetPoints()[i];
        const float coords[] = { p.u, p.v, 1.0f - p.u - p.v, 0.0f };
        if (std::fwrite(coords, sizeof(coords), 1, stdout) != 1)
            return 1;
    }
    for (int i = 0; i < domain.GetIndexCount(); i++) {
        const uint32_t index = domain.GetIndices()[i];
        if (index >= 19 || std::fwrite(&index, sizeof(index), 1, stdout) != 1)
            return 1;
    }
    return std::fflush(stdout) != 0;
}

/* SPDX-License-Identifier: GPL-2.0-or-later */
#version 450
#extension GL_EXT_shader_explicit_arithmetic_types_int64 : require

layout(location = 0, component = 0) flat out uint64_t first;
layout(location = 0, component = 2) flat out uint64_t second;
layout(location = 1) flat out u64vec2 pair_value;
layout(location = 2) flat out i64vec3 triple;
layout(location = 4) flat out u64vec4 quad;
layout(location = 6) flat out uint ordinary;
#ifdef BLOCK_VARYINGS
#ifdef BLOCK_BASE_LOCATION
layout(location = 7) out VaryingBlock {
    flat int64_t nested[2][2];
    flat u64vec3 row[1];
    noperspective vec2 position;
    flat uint index;
} block_values;
#else
out VaryingBlock {
    layout(location = 7) flat int64_t nested[2][2];
    layout(location = 11) flat u64vec3 row[1];
    layout(location = 13) noperspective vec2 position;
    layout(location = 14) flat uint index;
} block_values;
#endif
#endif
#ifdef ARRAY_VARYINGS
layout(location = 7) flat out int64_t matrix_values[2][2];
layout(location = 11) flat out u64vec3 row_values[2];
#endif

void write_varyings(uint index) {
    uint64_t bias = uint64_t(index);
    first = 0xfedcba9876543210ul + bias;
    second = 0x12345678abcdef01ul + bias;
    pair_value = u64vec2(0x123456789abcdef0ul, 0x0fedcba987654321ul) + bias;
    triple = i64vec3(-0x555566667777888l, 0x123321feaabbccddl, -0x111122223333444l);
    triple[index % 3u] -= int64_t(bias);
    quad = u64vec4(0x10000000aaaabbbbul, 0x20000000bbbbccccul,
                   0x30000000ccccddddul, 0x40000000ddddeeeeul) + bias;
    ordinary = 13u + index;
#ifdef BLOCK_VARYINGS
    for (uint i = 0; i < 2; i++) {
        for (uint j = 0; j < 2; j++)
            block_values.nested[i][j] = -0x100001234567890l + int64_t(23u * i + 7u * j + index);
    }
    block_values.row[0] = u64vec3(first, second, 0x50000000aaaabbbbul + bias);
    block_values.position = vec2(0.25, 0.75);
    block_values.index = ordinary;
#endif
#ifdef ARRAY_VARYINGS
    for (uint i = 0; i < 2; i++) {
        for (uint j = 0; j < 2; j++)
            matrix_values[i][j] = -0x100001234567890l + int64_t(23u * i + 7u * j + index);
    }
    row_values[0] = u64vec3(first, second, 0x50000000aaaabbbbul);
    row_values[1] = u64vec3(second, first, 0x60000000ccccddddul);
    row_values[index % 2u] += bias;
#endif
}

void main() {
    const vec2 positions[3] = vec2[3](vec2(-1, -1), vec2(3, -1), vec2(-1, 3));
    gl_Position = vec4(positions[gl_VertexIndex], 0, 1);
    if (gl_VertexIndex == 0) {
        write_varyings(uint(gl_InstanceIndex));
        return;
    }
    write_varyings(uint(gl_VertexIndex + gl_InstanceIndex));
}

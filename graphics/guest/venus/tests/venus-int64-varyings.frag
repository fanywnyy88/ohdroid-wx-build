/* SPDX-License-Identifier: GPL-2.0-or-later */
#version 450
#extension GL_EXT_shader_explicit_arithmetic_types_int64 : require

layout(location = 0, component = 0) flat in uint64_t first;
layout(location = 0, component = 2) flat in uint64_t second;
layout(location = 1) flat in u64vec2 pair_value;
layout(location = 2) flat in i64vec3 triple;
layout(location = 4) flat in u64vec4 quad;
layout(location = 6) flat in uint ordinary;
#ifdef BLOCK_VARYINGS
#ifdef BLOCK_BASE_LOCATION
layout(location = 7) in VaryingBlock {
    flat int64_t nested[2][2];
    flat u64vec3 row[1];
    noperspective vec2 position;
    flat uint index;
} block_values;
#else
in VaryingBlock {
    layout(location = 7) flat int64_t nested[2][2];
    layout(location = 11) flat u64vec3 row[1];
    layout(location = 13) noperspective vec2 position;
    layout(location = 14) flat uint index;
} block_values;
#endif
#endif
#ifdef ARRAY_VARYINGS
layout(location = 7) flat in int64_t matrix_values[2][2];
layout(location = 11) flat in u64vec3 row_values[2];
#endif
layout(location = 0) out vec4 color;

bool check_triple() {
    const int64_t expected[3] = int64_t[3](-0x555566667777888l, 0x123321feaabbccdcl, -0x111122223333444l);
    for (uint i = 0; i < 3; i++) {
        if (triple[i] != expected[i])
            return false;
    }
    return true;
}

#ifdef ARRAY_VARYINGS
bool check_arrays() {
    for (uint i = 0; i < 2; i++) {
        for (uint j = 0; j < 2; j++) {
            int64_t expected = -0x100001234567890l + int64_t(23u * i + 7u * j + 1u);
            if (matrix_values[i][j] != expected)
                return false;
        }
    }
    return row_values[0] == u64vec3(0xfedcba9876543211ul, 0x12345678abcdef02ul, 0x50000000aaaabbbbul) &&
           row_values[1] == u64vec3(0x12345678abcdef03ul, 0xfedcba9876543212ul, 0x60000000ccccdddeul);
}
#endif

#ifdef BLOCK_VARYINGS
bool check_block() {
    for (uint i = 0; i < 2; i++) {
        for (uint j = 0; j < 2; j++) {
            int64_t expected = -0x100001234567890l + int64_t(23u * i + 7u * j + 1u);
            if (block_values.nested[i][j] != expected)
                return false;
        }
    }
    return block_values.row[0] ==
               u64vec3(0xfedcba9876543211ul, 0x12345678abcdef02ul, 0x50000000aaaabbbcul) &&
           block_values.position == vec2(0.25, 0.75) && block_values.index == 14u;
}
#endif

void main() {
    const u64vec2 expected_pair = u64vec2(0x123456789abcdef1ul, 0x0fedcba987654322ul);
    const u64vec4 expected_quad = u64vec4(0x10000000aaaabbbcul, 0x20000000bbbbcccdul,
                                         0x30000000ccccdddeul, 0x40000000ddddeeeful);
    color = vec4(first == 0xfedcba9876543211ul && second == 0x12345678abcdef02ul,
                 pair_value == expected_pair, check_triple(), quad == expected_quad && ordinary == 14u);
#ifdef BLOCK_VARYINGS
    if (!check_block())
        color.a = 0.0;
#endif
#ifdef ARRAY_VARYINGS
    if (!check_arrays())
        color.a = 0.0;
#endif
}

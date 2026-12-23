// SPDX-License-Identifier: GPL-2.0-or-later
RWByteAddressBuffer args : register(u0);
RWStructuredBuffer<uint> marks : register(u1);

[numthreads(1, 1, 1)]
void fill_args()
{
    args.Store4(16, uint4(6, 1, 6, 5));
    args.Store4(32, uint4(6, 1, 12, 6));
    args.Store4(52, uint4(6, 1, 2, asuint(-5)));
    args.Store(68, 7);
    marks[0] = 101;
    marks[1] = 202;
    marks[2] = 303;
    marks[3] = 0x13579bdf;
}

uint write_fragment(float4 pos : SV_Position, nointerpolation uint value : COLOR) : SV_Target
{
    InterlockedAdd(marks[(uint)pos.x], value);
    return value;
}

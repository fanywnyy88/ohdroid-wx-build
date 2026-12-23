// SPDX-License-Identifier: GPL-2.0-or-later
struct I { float4 attr : ATTRIB; };
struct O { float4 attr : OUT_VALUE; float4 pos : SV_Position; };

[maxvertexcount(2)]
void main(point I input[1], inout PointStream<O> a, inout PointStream<O> b) {
    O value;
    value.attr = input[0].attr;
    value.pos = float4(0.25, 0.5, 0.125, 1);
    a.Append(value);
    value.attr += float4(13, 19, 23, 31);
    value.pos.x = 0.75;
    b.Append(value);
}

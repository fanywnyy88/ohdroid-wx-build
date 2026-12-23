// SPDX-License-Identifier: GPL-2.0-or-later
struct I { float4 attr : ATTRIB; };
struct O { float4 attr : OUT_VALUE; };
[maxvertexcount(2)] void main(point I input[1], inout PointStream<O> a, inout PointStream<O> b) {
  O value; value.attr = input[0].attr; a.Append(value);
  value.attr = input[0].attr + float4(13,19,23,31); b.Append(value);
}

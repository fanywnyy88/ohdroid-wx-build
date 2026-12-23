// SPDX-License-Identifier: GPL-2.0-or-later
RWStructuredBuffer<uint> counter_values : register(u0);
AppendStructuredBuffer<uint> append_values : register(u0);
ConsumeStructuredBuffer<uint> consume_values : register(u0);
RWBuffer<uint> typed_values : register(u1);
RWTexture2D<uint> pixels : register(u2);

[numthreads(1, 1, 1)]
void count_and_write()
{
    uint index = counter_values.IncrementCounter();
    if (index < 8) {
        counter_values[index] = 100 + index;
        typed_values[index] = 200 + index;
        pixels[uint2(index, 0)] = 300 + index;
    }
}

[numthreads(1, 1, 1)]
void append_items()
{
    append_values.Append(41);
    append_values.Append(43);
    append_values.Append(47);
}

[numthreads(1, 1, 1)]
void consume_items()
{
    typed_values[0] = consume_values.Consume();
    typed_values[1] = consume_values.Consume();
    typed_values[7] = consume_values.Consume();

    uint previous;
    InterlockedAdd(pixels[uint2(2, 0)], 30, previous);
    pixels[uint2(0, 1)] = previous;
    pixels[uint2(1, 1)] = pixels[uint2(3, 0)];
}

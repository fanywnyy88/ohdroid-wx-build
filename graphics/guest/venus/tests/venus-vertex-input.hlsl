// SPDX-License-Identifier: GPL-2.0-or-later

[[vk::binding(0, 0)]] RWStructuredBuffer<uint> uav;

struct Input {
    [[vk::location(0)]] float2 position : POSITION;
    [[vk::location(1)]] float2 normalized : COLOR;
    [[vk::location(2)]] int signed_value : VALUE0;
    [[vk::location(3)]] uint instance_value : VALUE1;
    uint vertex : SV_VertexID;
    uint instance : SV_InstanceID;
};

struct Output {
    float4 position : SV_Position;
    [[vk::location(0)]] nointerpolation uint ticket : COLOR;
};

Output main(Input input)
{
    Output output;
    output.position = float4(4, 4, 0, 1);
    output.ticket = 0;
    float2 expected = float2(32 + input.vertex, 250 - input.vertex) / 255.0;
    if (any(abs(input.normalized - expected) > 0.00001) ||
        input.signed_value != -13 * int(input.vertex) ||
        input.instance_value != 2 * input.instance + 5)
        return output;

    uint old_count;
    InterlockedAdd(uav[0], 1, old_count);
    output.ticket = old_count + 1;
    InterlockedExchange(uav[1 + input.instance * 16 + input.vertex], output.ticket, old_count);
    output.position = float4(input.position.x + float(input.instance - 2),
                             input.position.y, float(output.ticket) / 32, 1);
    return output;
}

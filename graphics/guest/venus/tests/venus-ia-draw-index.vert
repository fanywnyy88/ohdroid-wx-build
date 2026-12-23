// SPDX-License-Identifier: GPL-2.0-or-later
#version 450
#extension GL_ARB_shader_draw_parameters : require

out gl_PerVertex {
    vec4 gl_Position;
};
layout(location = 0) flat out uint draw_index;
#ifdef COUNT_INSTANCE_BATCHES
layout(location = 1) flat out uint last_instance;
#endif
#ifdef COUNT_INSTANCE_ATTRIBUTES
layout(location = 0) in uint attribute_value;
#endif

void main()
{
    const vec2 positions[3] = vec2[3](vec2(-1, -1), vec2(3, -1), vec2(-1, 3));
    draw_index = uint(gl_DrawIDARB);
    // Overflow still submits the original large draw. Only the same
    // initial instances as the ordinary reference contribute fragments.
    const int first = gl_BaseInstanceARB;
    bool last = false;
#ifdef COUNT_INSTANCE_BATCHES
    last = draw_index == 128 && gl_InstanceIndex == first + 262143;
    last_instance = uint(last);
#endif
    bool visible = last || !((first == 2 && gl_InstanceIndex > 2) || (first == 4 && gl_InstanceIndex > 5));
#ifdef COUNT_INSTANCE_ATTRIBUTES
    visible = visible && attribute_value == ((uint(gl_InstanceIndex) ^ 0x397bu) & 0xffffu);
#endif
    if (!visible)
        gl_Position = vec4(3, 3, 3, 1);
    else
        gl_Position = vec4(positions[gl_VertexIndex % 3], 0, 1);
}

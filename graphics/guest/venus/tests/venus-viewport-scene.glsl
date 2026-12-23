// SPDX-License-Identifier: GPL-2.0-or-later
layout(push_constant) uniform Scene {
    vec4 viewport[2];
    vec4 scissor[2];
    vec4 depth_range;
    vec4 depth;
    vec4 target;
} scene;

vec4 source_position(int vertex, uint view_index)
{
    const vec2 positions[] = vec2[3](vec2(-1, -1), vec2(3, -1), vec2(-1, 3));
    const float weights[] = float[3](0.5, 1.0, 2.0);
    const float w = weights[vertex];
    return vec4(positions[vertex] * w, scene.depth[view_index] * w, w);
}

#if !defined(NATIVE_VIEWPORTS) && !defined(VIEWPORT_GEOMETRY)
vec4 map_position(vec4 position, uint view_index, out float clip_planes[6])
{
    const vec4 view = scene.viewport[view_index];
    const vec4 rect = scene.scissor[view_index];
    const vec2 corner0 = 2.0 * (rect.xy - view.xy) / view.zw - 1.0;
    const vec2 corner1 = 2.0 * (rect.zw - view.xy) / view.zw - 1.0;
    const vec2 lower = max(vec2(-1.0), min(corner0, corner1));
    const vec2 upper = min(vec2(1.0), max(corner0, corner1));
    clip_planes[0] = position.x - lower.x * position.w;
    clip_planes[1] = upper.x * position.w - position.x;
    clip_planes[2] = position.y - lower.y * position.w;
    clip_planes[3] = upper.y * position.w - position.y;
    clip_planes[4] = position.z;
    clip_planes[5] = position.w - position.z;

    const vec2 scale = view.zw / scene.target.xy;
    const vec2 translation = (2.0 * view.xy + view.zw) / scene.target.xy - 1.0;
    position.xy = scale * position.xy + translation * position.w;
    const float min_depth = scene.depth_range[2u * view_index];
    const float max_depth = scene.depth_range[2u * view_index + 1u];
    position.z = (max_depth - min_depth) * position.z + min_depth * position.w;
    return position;
}
#endif

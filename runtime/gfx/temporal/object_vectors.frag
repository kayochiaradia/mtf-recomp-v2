#version 450
// doc: docs/dev/reference/vk-backend.md#previous-position-vertex-variant
layout(location = 15) in vec4 previous;
layout(location = 0) out uvec2 motionDepth;
layout(push_constant) uniform Projection {
    vec2 scale;
    vec2 origin; // unjittered viewport centre plus current viewport displacement
} view;

void main() {
    if (!(previous.w > 0.0)) discard;
    vec2 delta = previous.xy / previous.w * view.scale + view.origin - gl_FragCoord.xy;
    if (!all(lessThanEqual(abs(delta), abs(view.scale) * 2.0))) discard;
    motionDepth = uvec2(packHalf2x16(delta), floatBitsToUint(gl_FragCoord.z));
}

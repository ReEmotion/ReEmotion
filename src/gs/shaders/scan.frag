#version 450
layout(set = 0, binding = 0) uniform usampler2D image;
layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 color;
layout(push_constant) uniform P { uvec4 display; }
pc;
void main() {
  ivec2 q = ivec2(uv * vec2(pc.display.xy)) + ivec2(pc.display.zw);
  color = vec4(texelFetch(image, q, 0).rgb, 255) / 255.0;
}

#version 450
layout(set = 0, binding = 0) uniform sampler2D img;
layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 cor;
void main() {
    vec3 c = textureLod(img, uv, 0.0).rgb;
    float l = dot(c, vec3(0.299, 0.587, 0.114));
    c = mix(vec3(l), c, 0.90);
    c = pow(max(c, 0.0), vec3(0.92));
    c *= vec3(0.97, 0.99, 1.02);
    cor = vec4(clamp(c, 0.0, 1.0), 1.0);
}

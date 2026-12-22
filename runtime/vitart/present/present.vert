#version 450
// Triângulo que cobre o viewport inteiro, sem buffer de vértices.
// rot gira o quadro para a orientação natural da tela (pré-rotação: o compositor do Android não precisa girar a
// imagem). uvr é o trecho da imagem de origem mostrado (u0, v0, u1, v1): o modo "preencher com corte" mostra só uma
// parte; no resto dos casos é (0, 0, 1, 1).
layout(push_constant) uniform P {
    int rot;
    vec4 uvr;
} pc;
layout(location = 0) out vec2 uv;
void main() {
    vec2 p = vec2(float((gl_VertexIndex << 1) & 2), float(gl_VertexIndex & 2));
    uv = mix(pc.uvr.xy, pc.uvr.zw, p);
    vec2 c = p * 2.0 - 1.0;
    if (pc.rot == 1) c = vec2(-c.y, c.x);
    else if (pc.rot == 2) c = -c;
    else if (pc.rot == 3) c = vec2(c.y, -c.x);
    gl_Position = vec4(c, 0.0, 1.0);
}

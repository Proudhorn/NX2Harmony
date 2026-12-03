#version 450
/* T22.g: the probe filter chain's vertex shader b98b7158 as its disassembly has it (envprobe, seed-fill4 pack entry 25626):
   position (2 a.x, 2 a.y, 1, 1), and the six cube-face directions of the 2x2 face square at that point as varyings. */
layout(location = 0) in vec4 a;
layout(location = 0) out vec4 v0;
layout(location = 1) out vec4 v1;
layout(location = 2) out vec4 v2;
layout(location = 3) out vec4 v3;
layout(location = 4) out vec4 v4;
layout(location = 5) out vec4 v5;
void main() {
    float x = a.x * 2.0, y = a.y * 2.0;
    gl_Position = vec4(x, y, 1.0, 1.0);
    v0 = vec4(1.0, y, -x, 1.0);
    v1 = vec4(-1.0, y, x, 1.0);
    v2 = vec4(x, 1.0, -y, 1.0);
    v3 = vec4(x, -1.0, y, 1.0);
    v4 = vec4(x, y, 1.0, 1.0);
    v5 = vec4(-x, y, -1.0, 1.0);
}

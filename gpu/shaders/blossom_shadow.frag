#version 450
// Shadow pass for blossoms: only the petal-shaped alpha test.
layout(location = 2) in vec2 vLocal;
const float PI = 3.14159265;
float petalMask(vec2 q) {
    float w = 0.55 * sin(clamp(q.y, 0.0, 1.0) * PI * 0.92 + 0.15);
    return step(abs(q.x), w) * step(0.0, q.y) * step(q.y, 1.0);
}
void main() {
    float r = length(vLocal);
    float a = atan(vLocal.y, vLocal.x);
    float sector = 2.0 * PI / 5.0;
    float local = mod(a + sector * 0.5, sector) - sector * 0.5;
    if (petalMask(vec2(sin(local) * r, cos(local) * r) / 0.95) < 0.5) discard;
}

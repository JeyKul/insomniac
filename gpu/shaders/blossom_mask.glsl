// Sakura flower shapes shared by the blossom shaders.
// Petal space: base at origin, tip at y = 1; rounded, notched at the tip.
float petalMask(vec2 q) {
    float w = 0.55 * sin(clamp(q.y, 0.0, 1.0) * PI * 0.92 + 0.15);
    float notch = 0.18 * exp(-q.x * q.x / 0.006) * smoothstep(0.75, 1.0, q.y);
    return step(abs(q.x), w) * step(0.0, q.y) * step(q.y, 1.0 - notch);
}

// Five petals around the centre of the quad (p in -1..1).
float flowerMask(vec2 p) {
    float r = length(p);
    float a = atan(p.y, p.x);
    float sector = 2.0 * PI / 5.0;
    float local = mod(a + sector * 0.5, sector) - sector * 0.5;
    return petalMask(vec2(sin(local) * r, cos(local) * r) / 0.95);
}

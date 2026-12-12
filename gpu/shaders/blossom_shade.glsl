// Lit flower/petal colour; expects vWorld, vNormal, vLocal, vTint inputs.
vec4 blossomColor() {
    vec2 p = vLocal;
    float r = length(p);
    vec3 n = normalize(vNormal);
    if (!gl_FrontFacing) n = -n;
    float edge = clamp(r, 0.0, 1.0);
    vec3 albedo = mix(vec3(0.98, 0.80, 0.86), vec3(0.94, 0.52, 0.68), edge * 0.7) * vTint;
    if (P.shape == 0) {
        albedo = mix(albedo, vec3(0.78, 0.22, 0.36), smoothstep(0.35, 0.0, r) * 0.85);
        // Stamens: tiny dots near the center.
        float ang = atan(p.y, p.x);
        float dots = step(0.82, sin(ang * 9.0)) * step(0.16, r) * step(r, 0.3);
        albedo = mix(albedo, vec3(0.95, 0.80, 0.30), dots);
    }
    vec3 color = shade(albedo, n, vWorld, 0.9, 0.55) * 0.82;
    return vec4(applyFog(color, vWorld), 1.0);
}

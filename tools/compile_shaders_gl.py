#!/usr/bin/env python3
"""Translate gpu/shaders/*.{vert,frag,comp} (Vulkan GLSL) into OpenGL ES 3.10
and desktop OpenGL 4.30 sources, plus the reduced OpenGL ES 3.00 / GL 3.30
set (scene compute passes as fragment shaders), and embed them in
gpu/src/generated/shaders_gl.inc. The OpenGL backend runs exactly the shader
code the Vulkan SPIR-V is compiled from; only the API glue differs:

  * descriptor sets are dropped (everything is set 0); bindings map to GL
    texture units, image units and buffer bindings of the same number
  * push-constant blocks become plain uniform structs named P
  * gl_VertexIndex / gl_InstanceIndex -> gl_VertexID / gl_InstanceID
  * Vulkan clip space (depth 0..1) -> GL clip space (-1..1) in every vertex
    shader, so the stored depth values are identical

Window y is (ndc.y + 1) / 2 * height in both APIs, so render targets have the
same memory layout and gl_FragCoord / dFdy agree. Only the front-face sign
convention differs; the backend compensates with glFrontFace(GL_CW).

Run after editing shaders. Validates every output with glslangValidator when
it is on PATH (or GLSLANG is set); --check fails if the committed file is stale."""
import os, re, shutil, subprocess, sys, tempfile

root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
src = os.path.join(root, "gpu", "shaders")
out = os.path.join(root, "gpu", "src", "generated", "shaders_gl.inc")
glslang = os.environ.get("GLSLANG") or shutil.which("glslangValidator")

STAGES = {"vert": "VERT", "frag": "FRAG", "comp": "COMP"}
# Vertex shaders drawn twice with depth EQUAL (blossom depth pre-pass, then the
# lit pass) in different programs: GL only guarantees identical positions
# across programs for invariant outputs. Elsewhere invariance would only cost
# speed (some drivers then skip their position-only binning variants).
INVARIANT = {"blossom.vert"}


def inline(path, seen=()):
    text = []
    for line in open(path).read().splitlines():
        m = re.match(r'\s*#include\s+"([^"]+)"', line)
        if m:
            inc = os.path.join(src, m.group(1))
            if inc in seen:
                raise SystemExit(f"recursive include {inc}")
            text.extend(inline(inc, seen + (inc,)))
        else:
            text.append(line)
    return text


# Dialects: (version line, ES?, reduced). The reduced pair (ES 3.00 / GL 3.30)
# has no compute shaders, no binding qualifiers and no varying locations.
DIALECTS = {
    "es": ("#version 310 es", True, False),
    "core": ("#version 430 core", False, False),
    "gl3_es": ("#version 300 es", True, True),
    "gl3_core": ("#version 330 core", False, True),
}
# Compute passes of the scene that the reduced dialects run as fragment shaders
# (one fragment per output texel; the engine draws a full-screen triangle into
# the target). The compute and bandwidth tests' kernels are not converted.
COMPUTE_AS_FRAGMENT = {"bloom_down.comp", "bloom_up.comp", "volumetric.comp"}


def strip_bindings(body, bindings):
    """layout(binding = N, ...) uniform X y -> record (y or block X, N), drop the binding."""
    def repl(m):
        quals = [q.strip() for q in m.group(1).split(",") if q.strip()]
        binding = None
        rest = []
        for q in quals:
            b = re.fullmatch(r"binding\s*=\s*(\d+)", q)
            if b:
                binding = int(b.group(1))
            else:
                rest.append(q)
        if binding is None:
            return m.group(0)
        type_, var = m.group(2), m.group(3)
        if var:  # sampler2D name
            bindings.append((var.strip(), binding, 0))
        else:    # uniform block: layout(...) uniform Block {
            bindings.append((type_, binding, 1))
        return ("layout(" + ", ".join(rest) + ") " if rest else "") + "uniform " + type_ + (var or "")
    return re.sub(r"layout\s*\(([^)]*)\)\s*uniform\s+(\w+)(\s+\w+)?", repl, body)


def translate(name, dialect, bindings=None):
    version, es, reduced = DIALECTS[dialect]
    ext = name.rsplit(".", 1)[1]
    stage = STAGES[ext]
    as_fragment = reduced and name in COMPUTE_AS_FRAGMENT
    body = "\n".join(l for l in inline(os.path.join(src, name)) if not l.startswith("#version"))
    body = re.sub(r"\bset\s*=\s*\d+\s*,\s*", "", body)
    body = re.sub(r",\s*set\s*=\s*\d+", "", body)
    body = re.sub(r"layout\s*\(\s*push_constant\s*\)\s*uniform\s+(\w+)", r"uniform struct \1", body)
    head = [version, "#define INS_GL 1"]
    fragment_decls = []
    if as_fragment:
        stage = "FRAG"
        body = re.sub(r"layout\s*\(\s*local_size[^)]*\)\s*in\s*;", "", body)
        body = re.sub(r"layout\s*\([^)]*\)\s*uniform\s+(?:writeonly\s+|readonly\s+)?image2D\s+\w+\s*;", "", body)
        fragment_decls = ["uniform vec2 ins_targetSize;", "out vec4 ins_fragOut;",
                 "#define imageSize(img) ivec2(ins_targetSize)",
                 "#define imageStore(img, xy, v) ins_fragOut = (v)",
                 "#define gl_GlobalInvocationID uvec3(uvec2(gl_FragCoord.xy), 0u)"]
    head.insert(1, f"#define STAGE_{stage} 1")
    if reduced:
        head.insert(2, "#define INS_GL3 1")
        body = strip_bindings(body, bindings if bindings is not None else [])
        # Varyings link by name: no locations on vertex outputs / fragment inputs.
        if stage == "VERT":
            body = re.sub(r"layout\s*\(\s*location\s*=\s*\d+\s*\)\s*((?:flat\s+)?out\b)", r"\1", body)
        else:
            body = re.sub(r"layout\s*\(\s*location\s*=\s*\d+\s*\)\s*((?:flat\s+)?in\b)", r"\1", body)
    if es:
        head += ["precision highp float;", "precision highp int;", "precision highp sampler2D;",
                 "precision highp sampler2DShadow;"] + ([] if reduced else ["precision highp image2D;"])
    head += fragment_decls
    if stage == "VERT":
        head += ["#define gl_VertexIndex gl_VertexID", "#define gl_InstanceIndex gl_InstanceID"]
        if name in INVARIANT:
            head += ["invariant gl_Position;"]
        head += ["#define main ins_main"]
    tail = []
    if stage == "VERT":
        tail = ["#undef main", "void main() {", "    ins_main();",
                "    gl_Position.z = 2.0 * gl_Position.z - gl_Position.w;", "}"]
    return "\n".join(head + [body] + tail) + "\n"


def validate(name, text, dialect):
    if not glslang:
        return
    ext = "frag" if DIALECTS[dialect][2] and name in COMPUTE_AS_FRAGMENT else name.rsplit(".", 1)[1]
    with tempfile.TemporaryDirectory() as tmp:
        path = os.path.join(tmp, "s." + ext)
        open(path, "w").write(text)
        r = subprocess.run([glslang, path], capture_output=True, text=True)
        if r.returncode != 0:
            sys.exit(f"{name} ({DIALECTS[dialect][0]}) does not compile:\n{r.stdout}{r.stderr}")


def literal(text):
    rows = []
    for line in text.splitlines():
        line = line.replace("\\", "\\\\").replace('"', '\\"')
        rows.append(f'    "{line}\\n"')
    return "\n".join(rows)


lines = ["// Generated by tools/compile_shaders_gl.py from gpu/shaders. Do not edit.", "",
         "// Uniform bindings of the reduced (ES 3.00 / GL 3.30) shaders, applied after linking:",
         "// samplers get glUniform1i(unit), blocks glUniformBlockBinding.",
         "struct GlBinding { const char* name; int binding; int block; };", ""]
for name in sorted(os.listdir(src)):
    if not name.endswith((".vert", ".frag", ".comp")):
        continue
    ident = name.replace(".", "_")
    for dialect in DIALECTS:
        reduced = DIALECTS[dialect][2]
        if reduced and name.endswith(".comp") and name not in COMPUTE_AS_FRAGMENT:
            continue
        bindings = []
        text = translate(name, dialect, bindings)
        validate(name, text, dialect)
        prefix = "gl3_" if reduced else "gl_"
        suffix = "es" if DIALECTS[dialect][1] else "core"
        lines.append(f"static const char {prefix}{ident}_{suffix}[] =")
        lines.append(literal(text) + ";")
        if dialect == "gl3_es":
            entries = "".join(f'{{"{n}", {b}, {k}}}, ' for n, b, k in bindings)
            lines.append(f"static const GlBinding gl3_{ident}_bind[] = {{{entries}{{nullptr, 0, 0}}}};")
    lines.append("")

text = "\n".join(lines)
if "--check" in sys.argv:
    current = open(out).read() if os.path.exists(out) else ""
    if current != text:
        sys.exit("gpu/src/generated/shaders_gl.inc is stale: run tools/compile_shaders_gl.py")
    print("shaders_gl.inc is up to date")
else:
    os.makedirs(os.path.dirname(out), exist_ok=True)
    open(out, "w").write(text)
    print(f"wrote {out}" + ("" if glslang else " (not validated: glslangValidator not found)"))

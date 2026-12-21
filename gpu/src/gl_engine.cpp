// Insomniac GPU benchmark: OpenGL backend (OpenGL ES 3.1 on Android, OpenGL
// 4.3 core on desktops). Runs the same five synthetic tests and the same
// Sakura frame as the Vulkan backend: identical geometry, textures, sizes,
// timing loop and shader code (translated from the same GLSL sources by
// tools/compile_shaders_gl.py). Render targets keep Vulkan's memory layout, so
// every pass reads and writes the same texels.
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#include "insomniac/insomniac_gpu.h"
#include "gpu_backends.hpp"
#include "sakura_geometry.hpp"
#include <zlib.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace insgpu {
namespace {

#include "gpu_shared.hpp"
#include "gl_platform.inc"
#include "generated/shaders_gl.inc"

// ---------------------------------------------------------------- GL helpers

void check_gl(const char* what) {
    const GLenum e = gl.GetError();
    if (e == GL_NO_ERROR) return;
    while (gl.GetError() != GL_NO_ERROR) {}
    char buf[96];
    std::snprintf(buf, sizeof(buf), "%s failed (GL error 0x%04X)%s", what, e,
                  e == GL_OUT_OF_MEMORY ? ": out of GPU memory" : "");
    throw GpuError(buf);
}

// One shader in every dialect: ES 3.10 / GL 4.30 (full) and ES 3.00 / GL 3.30
// (reduced, with the uniform bindings applied after linking).
struct ShaderSrc {
    const char* es;
    const char* core;
    const char* es3;
    const char* core3;
    const GlBinding* bind;
};
#define SRC(n) ShaderSrc{gl_##n##_es, gl_##n##_core, gl3_##n##_es, gl3_##n##_core, gl3_##n##_bind}
#define SRC_FULL(n) ShaderSrc{gl_##n##_es, gl_##n##_core, nullptr, nullptr, nullptr}
#define SRC_GL3(n) ShaderSrc{nullptr, nullptr, gl3_##n##_es, gl3_##n##_core, gl3_##n##_bind}

void clear_depth_one() {
    if (gl.ClearDepthf) gl.ClearDepthf(1.f);
    else gl.ClearDepth(1.0);
}

// Owns every GL object a test or the renderer creates.
class GlObjects {
public:
    ~GlObjects() {
        for (GLuint p : programs_) gl.DeleteProgram(p);
        if (!textures_.empty()) gl.DeleteTextures(static_cast<GLsizei>(textures_.size()), textures_.data());
        if (!samplers_.empty()) gl.DeleteSamplers(static_cast<GLsizei>(samplers_.size()), samplers_.data());
        if (!framebuffers_.empty()) gl.DeleteFramebuffers(static_cast<GLsizei>(framebuffers_.size()), framebuffers_.data());
        if (!buffers_.empty()) gl.DeleteBuffers(static_cast<GLsizei>(buffers_.size()), buffers_.data());
        if (!vaos_.empty()) gl.DeleteVertexArrays(static_cast<GLsizei>(vaos_.size()), vaos_.data());
        if (!queries_.empty()) gl.DeleteQueries(static_cast<GLsizei>(queries_.size()), queries_.data());
    }

    bool es = false;
    bool reduced = false;  // OpenGL ES 3.0 / GL 3.3

    const char* pick(const ShaderSrc& s, const char* name) const {
        const char* text = reduced ? (es ? s.es3 : s.core3) : (es ? s.es : s.core);
        if (!text) throw GpuError(std::string("shader ") + name + " is not available at this OpenGL level");
        return text;
    }

    GLuint shader(GLenum type, const char* src, const char* name) {
        const GLuint s = gl.CreateShader(type);
        gl.ShaderSource(s, 1, &src, nullptr);
        gl.CompileShader(s);
        GLint ok = 0;
        gl.GetShaderiv(s, GL_COMPILE_STATUS, &ok);
        if (!ok) {
            std::string log = info_log(s, true);
            gl.DeleteShader(s);
            throw GpuError(std::string("shader ") + name + " does not compile: " + log);
        }
        return s;
    }
    GLuint program(std::initializer_list<std::pair<GLenum, ShaderSrc>> stages, const char* name) {
        const GLuint p = gl.CreateProgram();
        std::vector<GLuint> shaders;
        for (const auto& st : stages) {
            const GLuint s = shader(st.first, pick(st.second, name), name);
            gl.AttachShader(p, s);
            shaders.push_back(s);
        }
        gl.LinkProgram(p);
        for (GLuint s : shaders) gl.DeleteShader(s);
        GLint ok = 0;
        gl.GetProgramiv(p, GL_LINK_STATUS, &ok);
        if (!ok) {
            std::string log = info_log(p, false);
            gl.DeleteProgram(p);
            throw GpuError(std::string("program ") + name + " does not link: " + log);
        }
        programs_.push_back(p);
        // GLSL ES 3.00 / 3.30 have no binding qualifiers: set them now.
        if (reduced) {
            for (const auto& st : stages) {
                for (const GlBinding* b = st.second.bind; b && b->name; ++b) {
                    if (b->block) {
                        const GLuint index = gl.GetUniformBlockIndex(p, b->name);
                        if (index != GL_INVALID_INDEX) gl.UniformBlockBinding(p, index, static_cast<GLuint>(b->binding));
                    } else {
                        const GLint loc = gl.GetUniformLocation(p, b->name);
                        if (loc >= 0) {
                            gl.UseProgram(p);
                            gl.Uniform1i(loc, b->binding);
                        }
                    }
                }
            }
            gl.UseProgram(0);
        }
        return p;
    }
    GLuint graphics(const ShaderSrc& vs, const ShaderSrc& fs, const char* name) {
        return program({{GL_VERTEX_SHADER, vs}, {GL_FRAGMENT_SHADER, fs}}, name);
    }
    // Depth-only passes: OpenGL ES needs a fragment shader in every program.
    GLuint depth_only(const ShaderSrc& vs, const char* name) {
        static const ShaderSrc kEmpty{"#version 310 es\nprecision highp float;\nvoid main() {}\n",
                                      "#version 430 core\nvoid main() {}\n",
                                      "#version 300 es\nprecision highp float;\nvoid main() {}\n",
                                      "#version 330 core\nvoid main() {}\n", nullptr};
        return graphics(vs, kEmpty, name);
    }
    GLuint compute(const ShaderSrc& cs, const char* name) {
        return program({{GL_COMPUTE_SHADER, cs}}, name);
    }

    GLuint texture(uint32_t w, uint32_t h, GLenum format, uint32_t levels = 1) {
        GLuint t = 0;
        gl.GenTextures(1, &t);
        textures_.push_back(t);
        gl.BindTexture(GL_TEXTURE_2D, t);
        if (gl.TexStorage2D) {
            gl.TexStorage2D(GL_TEXTURE_2D, static_cast<GLsizei>(levels), format, static_cast<GLsizei>(w), static_cast<GLsizei>(h));
        } else {
            // OpenGL 3.3 without ARB_texture_storage: allocate every level.
            GLenum fmt = GL_RGBA, type = GL_UNSIGNED_BYTE;
            if (format == GL_RG8) fmt = GL_RG;
            else if (format == GL_RGBA16F) type = GL_HALF_FLOAT;
            else if (format == GL_R11F_G11F_B10F) { fmt = GL_RGB; type = GL_UNSIGNED_INT_10F_11F_11F_REV; }
            else if (format == GL_DEPTH_COMPONENT32F) { fmt = GL_DEPTH_COMPONENT; type = GL_FLOAT; }
            for (uint32_t m = 0; m < levels; ++m)
                gl.TexImage2D(GL_TEXTURE_2D, static_cast<GLint>(m), static_cast<GLint>(format),
                              static_cast<GLsizei>(std::max(1u, w >> m)), static_cast<GLsizei>(std::max(1u, h >> m)), 0, fmt,
                              type, nullptr);
            gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, static_cast<GLint>(levels) - 1);
        }
        // Immutable textures with sampler objects: texture parameters are unused,
        // but core profiles require complete textures for image binding.
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, levels > 1 ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        check_gl("glTexStorage2D");
        return t;
    }
    GLuint sampler(GLint minFilter, GLint magFilter, GLint wrap) {
        GLuint s = 0;
        gl.GenSamplers(1, &s);
        samplers_.push_back(s);
        gl.SamplerParameteri(s, GL_TEXTURE_MIN_FILTER, minFilter);
        gl.SamplerParameteri(s, GL_TEXTURE_MAG_FILTER, magFilter);
        gl.SamplerParameteri(s, GL_TEXTURE_WRAP_S, wrap);
        gl.SamplerParameteri(s, GL_TEXTURE_WRAP_T, wrap);
        gl.SamplerParameteri(s, GL_TEXTURE_WRAP_R, wrap);
        return s;
    }
    GLuint framebuffer(GLuint color, GLuint depth) {
        GLuint f = 0;
        gl.GenFramebuffers(1, &f);
        framebuffers_.push_back(f);
        gl.BindFramebuffer(GL_FRAMEBUFFER, f);
        if (color) gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, color, 0);
        if (depth) gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, depth, 0);
        const GLenum draw = color ? GL_COLOR_ATTACHMENT0 : GL_NONE;
        gl.DrawBuffers(1, &draw);
        gl.ReadBuffer(draw);
        if (gl.CheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
            throw GpuError("render target format not supported by this driver");
        gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
        return f;
    }
    GLuint buffer(GLenum target, size_t bytes, const void* data, GLenum usage = GL_STATIC_DRAW) {
        GLuint b = 0;
        gl.GenBuffers(1, &b);
        buffers_.push_back(b);
        gl.BindBuffer(target, b);
        gl.BufferData(target, static_cast<GLsizeiptr>(bytes), data, usage);
        check_gl("glBufferData");
        return b;
    }
    GLuint vertex_array() {
        GLuint v = 0;
        gl.GenVertexArrays(1, &v);
        vaos_.push_back(v);
        return v;
    }
    GLuint query() {
        GLuint q = 0;
        gl.GenQueries(1, &q);
        queries_.push_back(q);
        return q;
    }

private:
    static std::string info_log(GLuint object, bool isShader) {
        GLint length = 0;
        if (isShader) gl.GetShaderiv(object, GL_INFO_LOG_LENGTH, &length);
        else gl.GetProgramiv(object, GL_INFO_LOG_LENGTH, &length);
        std::string log(static_cast<size_t>(std::max(1, length)), '\0');
        if (isShader) gl.GetShaderInfoLog(object, length, nullptr, &log[0]);
        else gl.GetProgramInfoLog(object, length, nullptr, &log[0]);
        log.resize(std::strlen(log.c_str()));
        return log.substr(0, 400);
    }
    std::vector<GLuint> programs_, textures_, samplers_, framebuffers_, buffers_, vaos_, queries_;
};


// Fixed-function state of a Vulkan PipelineDesc (cull mode is always none).
struct Raster {
    bool depthTest = true;
    bool depthWrite = true;
    GLenum depthFunc = GL_LEQUAL;
    bool depthBias = false;
    bool colorWrite = true;
    bool additive = false;
};

void apply(const Raster& r) {
    if (r.depthTest) gl.Enable(GL_DEPTH_TEST);
    else gl.Disable(GL_DEPTH_TEST);
    gl.DepthMask(r.depthWrite ? 1 : 0);
    gl.DepthFunc(r.depthFunc);
    if (r.depthBias) {
        gl.Enable(GL_POLYGON_OFFSET_FILL);
        gl.PolygonOffset(2.0f, 1.5f);  // slope, constant: as depthBiasSlope/ConstantFactor
    } else {
        gl.Disable(GL_POLYGON_OFFSET_FILL);
    }
    const GLboolean c = r.colorWrite ? 1 : 0;
    gl.ColorMask(c, c, c, c);
    if (r.additive) {
        gl.Enable(GL_BLEND);
        gl.BlendFunc(GL_ONE, GL_ONE);
    } else {
        gl.Disable(GL_BLEND);
    }
}

// Start of a Vulkan render pass: every attachment is cleared on load.
void begin_pass(GLuint fbo, uint32_t w, uint32_t h, bool color, bool depth, float clearAlpha) {
    gl.BindFramebuffer(GL_FRAMEBUFFER, fbo);
    gl.Viewport(0, 0, static_cast<GLsizei>(w), static_cast<GLsizei>(h));
    gl.ColorMask(1, 1, 1, 1);
    gl.DepthMask(1);
    gl.ClearColor(0.f, 0.f, 0.f, clearAlpha);
    clear_depth_one();
    gl.Clear((color ? GL_COLOR_BUFFER_BIT : 0) | (depth ? GL_DEPTH_BUFFER_BIT : 0));
}

// storeOp DONT_CARE: tilers skip writing the depth buffer back.
void discard_depth() {
    if (!gl.InvalidateFramebuffer) return;
    const GLenum att = GL_DEPTH_ATTACHMENT;
    gl.InvalidateFramebuffer(GL_FRAMEBUFFER, 1, &att);
}

void bind_texture(GLuint unit, GLuint texture, GLuint sampler) {
    gl.ActiveTexture(GL_TEXTURE0 + unit);
    gl.BindTexture(GL_TEXTURE_2D, texture);
    gl.BindSampler(unit, sampler);
}

void wait_sync(GLsync& s) {
    if (!s) return;
    for (;;) {
        const GLenum r = gl.ClientWaitSync(s, GL_SYNC_FLUSH_COMMANDS_BIT, 1000000000ull);
        if (r == GL_ALREADY_SIGNALED || r == GL_CONDITION_SATISFIED) break;
        if (r == GL_WAIT_FAILED) throw GpuError("glClientWaitSync failed (GPU hang or device lost)");
    }
    gl.DeleteSync(s);
    s = nullptr;
}

// Common context setup: Vulkan's conventions where GL has a choice.
void set_defaults() {
    gl.FrontFace(GL_CW);  // Vulkan's counter-clockwise, given the same memory layout
    gl.Disable(GL_CULL_FACE);
    gl.Disable(GL_SCISSOR_TEST);
    gl.Disable(GL_DITHER);
    gl.PixelStorei(GL_UNPACK_ALIGNMENT, 1);
    gl.PixelStorei(GL_PACK_ALIGNMENT, 1);
}

// Upload one texture of the pack with its full mip chain.
GLuint upload_packed(GlObjects& o, const PackedTexture& t) {
    const bool colour = t.channels == 3;
    const GLuint tex = o.texture(t.width, t.height, colour ? GL_SRGB8_ALPHA8 : GL_RG8, t.mips);
    for (uint32_t m = 0; m < t.mips; ++m)
        gl.TexSubImage2D(GL_TEXTURE_2D, static_cast<GLint>(m), 0, 0, static_cast<GLsizei>(std::max(1u, t.width >> m)),
                         static_cast<GLsizei>(std::max(1u, t.height >> m)), colour ? GL_RGBA : GL_RG, GL_UNSIGNED_BYTE,
                         t.levels[m].data());
    check_gl("texture upload");
    return tex;
}

const PackedTexture& find_packed(const std::vector<PackedTexture>& pack, const char* name) {
    for (const auto& t : pack)
        if (t.name == name) return t;
    throw GpuError(std::string("texture pack is missing ") + name);
}

// Result labels: the reduced level runs five of the six tests and is scored
// separately (it is never mixed with full results).
const char* api_id(bool reduced) { return reduced ? "opengl3" : "opengl"; }
std::string score_version(bool reduced) { return reduced ? std::string(INS_GPU_SCORE_VERSION) + "-GL3" : INS_GPU_SCORE_VERSION; }

// ---------------------------------------------------------------- synthetic tests

class GlSynthetic {
public:
    GlSynthetic(bool es, bool reduced) {
        objects_.es = es;
        objects_.reduced = reduced;
    }
    virtual ~GlSynthetic() = default;
    virtual void record(uint32_t iterations, uint64_t first) = 0;
    double work = 0.0;
    std::string detail;

protected:
    GlObjects objects_;
};

// ---- Geometry: instanced meshes, vertex throughput (triangles/s)
class GlGeometryTest : public GlSynthetic {
public:
    GlGeometryTest(bool es, bool reduced) : GlSynthetic(es, reduced) {
        std::vector<float> verts;
        std::vector<uint32_t> idx;
        build_test_icosphere(verts, idx);
        indexCount_ = static_cast<GLsizei>(idx.size());
        vao_ = objects_.vertex_array();
        gl.BindVertexArray(vao_);
        objects_.buffer(GL_ARRAY_BUFFER, verts.size() * sizeof(float), verts.data());
        objects_.buffer(GL_ELEMENT_ARRAY_BUFFER, idx.size() * sizeof(uint32_t), idx.data());
        gl.EnableVertexAttribArray(0);
        gl.VertexAttribPointer(0, 3, GL_FLOAT, 0, 24, reinterpret_cast<const void*>(0));
        gl.EnableVertexAttribArray(1);
        gl.VertexAttribPointer(1, 3, GL_FLOAT, 0, 24, reinterpret_cast<const void*>(12));
        gl.BindVertexArray(0);
        fbo_ = objects_.framebuffer(objects_.texture(kTestWidth, kTestHeight, GL_RGBA8),
                                    objects_.texture(kTestWidth, kTestHeight, GL_DEPTH_COMPONENT32F));
        program_ = objects_.graphics(SRC(t_geometry_vert), SRC(t_geometry_frag), "t_geometry");
        aspect_ = gl.GetUniformLocation(program_, "P.aspect");
        time_ = gl.GetUniformLocation(program_, "P.time");
        work = static_cast<double>(indexCount_ / 3) * kGeometryInstances;
        detail = geometry_detail(static_cast<uint32_t>(indexCount_ / 3));
    }
    void record(uint32_t iterations, uint64_t first) override {
        // One render pass per iteration, like one frame (see the Vulkan test).
        gl.UseProgram(program_);
        gl.BindVertexArray(vao_);
        for (uint32_t i = 0; i < iterations; ++i) {
            begin_pass(fbo_, kTestWidth, kTestHeight, true, true, 0.f);
            apply(Raster{});
            gl.Uniform1f(aspect_, static_cast<float>(kTestWidth) / kTestHeight);
            gl.Uniform1f(time_, geometry_time(first + i));
            gl.DrawElementsInstanced(GL_TRIANGLES, indexCount_, GL_UNSIGNED_INT, nullptr, kGeometryInstances);
            discard_depth();
        }
    }

private:
    GLuint vao_ = 0, fbo_ = 0, program_ = 0;
    GLint aspect_ = -1, time_ = -1;
    GLsizei indexCount_ = 0;
};

// ---- Texture & fill: multi-texture sampling, blending, overdraw (texels/s)
class GlTextureTest : public GlSynthetic {
public:
    GlTextureTest(bool es, bool reduced, GLuint emptyVao) : GlSynthetic(es, reduced), vao_(emptyVao) {
        const std::vector<PackedTexture> pack = load_texture_pack();
        for (int k = 0; k < 4; ++k) {
            const PackedTexture& t = find_packed(pack, kTextureTestMaps[k]);
            if (t.channels != 3) throw GpuError(std::string("texture pack entry ") + t.name + " is not a colour map");
            tex_[k] = upload_packed(objects_, t);
        }
        fbo_ = objects_.framebuffer(objects_.texture(kTestWidth, kTestHeight, GL_RGBA8), 0);
        // Trilinear, no anisotropy (as the Vulkan sampler).
        sampler_ = objects_.sampler(GL_LINEAR_MIPMAP_LINEAR, GL_LINEAR, GL_REPEAT);
        program_ = objects_.graphics(SRC(fullscreen_vert), SRC(t_texfill_frag), "t_texfill");
        offset_ = gl.GetUniformLocation(program_, "P.offset");
        work = 4.0 * kTestWidth * kTestHeight;  // four filtered samples per pixel per layer
        detail = texture_detail();
    }
    void record(uint32_t iterations, uint64_t first) override {
        gl.UseProgram(program_);
        gl.BindVertexArray(vao_);
        for (GLuint k = 0; k < 4; ++k) bind_texture(k, tex_[k], sampler_);
        Raster r;
        r.depthTest = r.depthWrite = false;
        r.additive = true;
        // One iteration = one blended full-screen layer; 16 layers per pass.
        for (uint32_t i = 0; i < iterations;) {
            begin_pass(fbo_, kTestWidth, kTestHeight, true, false, 0.f);
            apply(r);
            for (uint32_t layer = 0; layer < kTextureLayersPerPass && i < iterations; ++layer, ++i) {
                float push[2];
                texture_offset(first + i, push);
                gl.Uniform2f(offset_, push[0], push[1]);
                gl.DrawArrays(GL_TRIANGLES, 0, 3);
            }
        }
    }

private:
    GLuint vao_, tex_[4] = {}, fbo_ = 0, sampler_ = 0, program_ = 0;
    GLint offset_ = -1;
};

// ---- Shader math: full-screen procedural raymarch, fp32 (pixels/s)
class GlShaderMathTest : public GlSynthetic {
public:
    GlShaderMathTest(bool es, bool reduced, GLuint emptyVao) : GlSynthetic(es, reduced), vao_(emptyVao) {
        fbo_ = objects_.framebuffer(objects_.texture(kTestWidth, kTestHeight, GL_RGBA8), 0);
        program_ = objects_.graphics(SRC(fullscreen_vert), SRC(t_raymarch_frag), "t_raymarch");
        resolution_ = gl.GetUniformLocation(program_, "P.resolution");
        time_ = gl.GetUniformLocation(program_, "P.time");
        work = static_cast<double>(kTestWidth) * kTestHeight;
        detail = shader_detail();
    }
    void record(uint32_t iterations, uint64_t first) override {
        gl.UseProgram(program_);
        gl.BindVertexArray(vao_);
        Raster r;
        r.depthTest = r.depthWrite = false;
        for (uint32_t i = 0; i < iterations; ++i) {
            begin_pass(fbo_, kTestWidth, kTestHeight, true, false, 0.f);
            apply(r);
            gl.Uniform2f(resolution_, static_cast<float>(kTestWidth), static_cast<float>(kTestHeight));
            gl.Uniform1f(time_, raymarch_time(first + i));
            gl.DrawArrays(GL_TRIANGLES, 0, 3);
        }
    }

private:
    GLuint vao_, fbo_ = 0, program_ = 0;
    GLint resolution_ = -1, time_ = -1;
};

// ---- Compute: N-body + parallel reduction (interactions/s)
class GlComputeTest : public GlSynthetic {
public:
    GlComputeTest(bool es, bool reduced) : GlSynthetic(es, reduced) {
        std::vector<float> pos, vel;
        build_test_bodies(pos, vel);
        const size_t bytes = pos.size() * sizeof(float);
        a_ = objects_.buffer(GL_SHADER_STORAGE_BUFFER, bytes, pos.data(), GL_DYNAMIC_DRAW);
        b_ = objects_.buffer(GL_SHADER_STORAGE_BUFFER, bytes, pos.data(), GL_DYNAMIC_DRAW);
        v_ = objects_.buffer(GL_SHADER_STORAGE_BUFFER, vel.size() * sizeof(float), vel.data(), GL_DYNAMIC_DRAW);
        e_ = objects_.buffer(GL_SHADER_STORAGE_BUFFER, (kBodies / 256) * sizeof(float), nullptr, GL_DYNAMIC_DRAW);
        nbody_ = objects_.compute(SRC_FULL(t_nbody_comp), "t_nbody");
        reduce_ = objects_.compute(SRC_FULL(t_reduce_comp), "t_reduce");
        count_ = gl.GetUniformLocation(nbody_, "P.count");
        dt_ = gl.GetUniformLocation(nbody_, "P.dt");
        work = static_cast<double>(kBodies) * kBodies;
        detail = compute_detail();
    }
    void record(uint32_t iterations, uint64_t first) override {
        // The previous batch's dispatches may still be writing.
        gl.MemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
        gl.BindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, v_);
        gl.BindBufferBase(GL_SHADER_STORAGE_BUFFER, 3, e_);
        for (uint32_t i = 0; i < iterations; ++i) {
            const bool odd = ((first + i) & 1) != 0;
            gl.BindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, odd ? b_ : a_);
            gl.BindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, odd ? a_ : b_);
            gl.UseProgram(nbody_);
            gl.Uniform1ui(count_, kBodies);
            gl.Uniform1f(dt_, 0.01f);
            gl.DispatchCompute(kBodies / 256, 1, 1);
            gl.MemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
            gl.UseProgram(reduce_);
            gl.DispatchCompute(kBodies / 256, 1, 1);
            gl.MemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
        }
    }

private:
    GLuint a_ = 0, b_ = 0, v_ = 0, e_ = 0, nbody_ = 0, reduce_ = 0;
    GLint count_ = -1, dt_ = -1;
};

// ---- Bandwidth: multi-pass blur on large render targets (bytes/s effective)
class GlBandwidthTest : public GlSynthetic {
public:
    GlBandwidthTest(bool es, bool reduced, GLuint emptyVao) : GlSynthetic(es, reduced), vao_(emptyVao) {
        a_ = objects_.texture(kBlurWidth, kBlurHeight, GL_RGBA16F);
        b_ = objects_.texture(kBlurWidth, kBlurHeight, GL_RGBA16F);
        fbA_ = objects_.framebuffer(a_, 0);
        fbB_ = objects_.framebuffer(b_, 0);
        sampler_ = objects_.sampler(GL_LINEAR, GL_LINEAR, GL_CLAMP_TO_EDGE);
        program_ = objects_.graphics(SRC(fullscreen_vert), SRC(t_blur_frag), "t_blur");
        step_ = gl.GetUniformLocation(program_, "P.step");
        // Clear both targets once so the first pass samples defined data.
        for (GLuint fb : {fbA_, fbB_}) begin_pass(fb, kBlurWidth, kBlurHeight, true, false, 0.f);
        work = 2.0 * kBlurWidth * kBlurHeight * 16.0;
        detail = bandwidth_detail();
    }
    void record(uint32_t iterations, uint64_t) override {
        gl.UseProgram(program_);
        gl.BindVertexArray(vao_);
        Raster r;
        r.depthTest = r.depthWrite = false;
        for (uint32_t i = 0; i < iterations; ++i) {
            for (int pass = 0; pass < 2; ++pass) {
                begin_pass(pass == 0 ? fbB_ : fbA_, kBlurWidth, kBlurHeight, true, false, 0.f);
                apply(r);
                bind_texture(0, pass == 0 ? a_ : b_, sampler_);
                gl.Uniform2f(step_, pass == 0 ? 1.f / kBlurWidth : 0.f, pass == 0 ? 0.f : 1.f / kBlurHeight);
                gl.DrawArrays(GL_TRIANGLES, 0, 3);
            }
        }
    }

private:
    GLuint vao_, a_ = 0, b_ = 0, fbA_ = 0, fbB_ = 0, sampler_ = 0, program_ = 0;
    GLint step_ = -1;
};

std::unique_ptr<GlSynthetic> make_gl_synthetic(int test, bool es, bool reduced, GLuint emptyVao) {
    switch (test) {
    case kTestGeometry: return std::unique_ptr<GlSynthetic>(new GlGeometryTest(es, reduced));
    case kTestTexture: return std::unique_ptr<GlSynthetic>(new GlTextureTest(es, reduced, emptyVao));
    case kTestShaderMath: return std::unique_ptr<GlSynthetic>(new GlShaderMathTest(es, reduced, emptyVao));
    case kTestCompute: return std::unique_ptr<GlSynthetic>(new GlComputeTest(es, reduced));
    case kTestBandwidth: return std::unique_ptr<GlSynthetic>(new GlBandwidthTest(es, reduced, emptyVao));
    default: throw GpuError("unknown GPU test");
    }
}

// A context, its capabilities and the attribute-less VAO core profiles need.
struct GlSession {
    std::unique_ptr<GlContext> ctx;
    GlInfo info;
    GlObjects objects;
    GLuint emptyVao = 0;

    bool reduced;

    GlSession(bool onscreen, void* nativeWindow, int width, int height, bool reducedLevel) : reduced(reducedLevel) {
        ctx = make_context(onscreen, nativeWindow, width, height, reduced);
        info = query_info(*ctx);
        require_capabilities(info, reduced);
        objects.es = ctx->es;
        objects.reduced = reduced;
        set_defaults();
        emptyVao = objects.vertex_array();
    }
    ~GlSession() {
        if (gl.Finish) gl.Finish();
    }
};

std::string run_gl_synthetic(int test, int warmupMs, int durationMs, bool reduced) {
    g_progress = 0;
    g_cancel = false;
    warmupMs = std::max(0, std::min(10000, warmupMs));
    durationMs = std::max(500, std::min(60000, durationMs));
    GlSession session(false, nullptr, 64, 64, reduced);
    if (reduced && test == kTestCompute) {
        // The compute test is a compute-shader workload: there is nothing to run on ES 3.0 / GL 3.3.
        g_progress = 1000;
        std::ostringstream o;
        o << "{\"ok\":false,\"unsupported\":true,\"test\":\"" << kGpuTests[test].id << "\",\"name\":\""
          << kGpuTests[test].name << "\",\"unit\":\"" << kGpuTests[test].unit << "\",\"api\":\"" << api_id(true)
          << "\",\"scoreVersion\":\"" << score_version(true) << "\",\"device\":" << gl_device_json(session.info)
          << ",\"error\":\"compute shaders need OpenGL ES 3.1 / OpenGL 4.3\"}";
        return o.str();
    }
    std::unique_ptr<GlSynthetic> t = make_gl_synthetic(test, session.ctx->es, reduced, session.emptyVao);
    gl.Finish();
    check_gl("test setup");

    GLsync fences[2] = {nullptr, nullptr};
    int slot = 0;
    auto submit = [&](uint32_t n, uint64_t first) {
        wait_sync(fences[slot]);
        t->record(n, first);
        fences[slot] = gl.FenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
        gl.Flush();
        slot ^= 1;
    };
    auto wait_all = [&]() {
        wait_sync(fences[0]);
        wait_sync(fences[1]);
    };
    const SyntheticTiming timing = time_synthetic(warmupMs, durationMs, submit, wait_all);
    check_gl(kGpuTests[test].id);

    const bool cancelled = g_cancel.load();
    const double throughput = timing.seconds > 0.0 ? static_cast<double>(timing.iterations) * t->work / timing.seconds : 0.0;
    std::ostringstream o;
    o.setf(std::ios::fixed);
    o.precision(3);
    o << "{\"ok\":" << ((!cancelled && timing.iterations > 0) ? "true" : "false")
      << ",\"test\":\"" << kGpuTests[test].id << "\",\"name\":\"" << kGpuTests[test].name << "\""
      << ",\"unit\":\"" << kGpuTests[test].unit << "\",\"api\":\"" << api_id(reduced) << "\""
      << ",\"glVersion\":\"" << json_escape(session.info.version) << "\""
      << ",\"scoreVersion\":\"" << score_version(reduced) << "\""
      << ",\"throughput\":" << throughput << ",\"iterations\":" << timing.iterations << ",\"seconds\":" << timing.seconds
      << ",\"workPerIteration\":" << t->work << ",\"batch\":" << timing.batch
      << ",\"warmupMs\":" << warmupMs << ",\"durationMs\":" << durationMs
      << ",\"params\":" << t->detail
      << ",\"device\":" << gl_device_json(session.info)
      << ",\"error\":\"" << (cancelled ? "cancelled" : "") << "\"}";
    t.reset();
    return o.str();
}

// ---------------------------------------------------------------- the Sakura scene

constexpr int kGlFramesInFlight = 2;

class GlSakuraRenderer {
public:
    GlSakuraRenderer(GlSession& s, uint32_t width, uint32_t height) : s_(s), o_(s.objects), width_(width), height_(height) {
        geo_ = build_sakura_scene(kGrassCandidates);
        create_targets();
        load_textures();
        create_programs();
        upload_geometry();
        for (auto& f : frames_) {
            for (auto& u : f.ubo) u = o_.buffer(GL_UNIFORM_BUFFER, sizeof(SceneUniforms), nullptr, GL_DYNAMIC_DRAW);
            if (s_.info.timerQueries)
                for (auto& q : f.queries) q = o_.query();
        }
        gl.Finish();
        check_gl("scene setup");
    }
    ~GlSakuraRenderer() {
        for (auto& f : frames_) wait_sync(f.fence);
    }

    size_t blossom_count() const { return geo_.blossoms.size(); }
    size_t grass_count() const { return geo_.grass.size(); }
    size_t triangle_count() const { return (geo_.terrainIndices.size() + geo_.meshIndices.size()) / 3; }
    const char* scene_color_format() const { return sceneColor_ == GL_R11F_G11F_B10F ? "B10G11R11" : "RGBA16F"; }

    // Render one frame of scene time `sceneFrame` into the offscreen target;
    // onscreen also shows it in the window (flipped blit: GL's default
    // framebuffer is bottom-up).
    void render(double sceneFrame, bool onscreen, float overlayFps) {
        Frame& f = frames_[slot_];
        const auto t0 = Clock::now();
        wait_sync(f.fence);
        waitMs_[0] += std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
        collect_timestamps(f);
        for (int v = 0; v < 2; ++v) {
            const SceneUniforms u = scene_uniforms(geo_.treeBase[1], width_, height_, sceneFrame, v == 0);
            gl.BindBuffer(GL_UNIFORM_BUFFER, f.ubo[v]);
            gl.BufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(u), &u);
        }
        stamp(f, 0);
        record_scene(f);
        record_composite(static_cast<int>(sceneFrame), overlayFps);
        stamp(f, 6);
        f.queriesPending = s_.info.timerQueries;
        if (onscreen) {
            int w = 0, h = 0;
            s_.ctx->drawable_size(w, h);
            if (w > 0 && h > 0) {
                gl.BindFramebuffer(GL_READ_FRAMEBUFFER, fbOffscreen_);
                gl.BindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
                gl.BlitFramebuffer(0, 0, static_cast<GLint>(width_), static_cast<GLint>(height_), 0, h, w, 0,
                                   GL_COLOR_BUFFER_BIT, GL_LINEAR);
            }
            const auto t1 = Clock::now();
            s_.ctx->swap();
            waitMs_[2] += std::chrono::duration<double, std::milli>(Clock::now() - t1).count();
            ++waitFrames_;
        }
        f.fence = gl.FenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
        gl.Flush();
        slot_ = (slot_ + 1) % kGlFramesInFlight;
    }

    void wait_idle() {
        for (auto& f : frames_) wait_sync(f.fence);
    }
    void collect_pending() {
        for (auto& f : frames_) collect_timestamps(f);
    }
    void reset_timing() {
        for (double& w : waitMs_) w = 0.0;
        waitFrames_ = 0;
        for (auto& f : frames_) f.queriesPending = false;
        for (double& v : passSum_) v = 0.0;
        passSamples_ = 0;
    }
    std::string pass_json() const {
        std::ostringstream o;
        o.setf(std::ios::fixed);
        o.precision(3);
        o << "{";
        if (passSamples_ > 0)
            for (int i = 0; i < kStamps - 1; ++i)
                o << (i ? "," : "") << "\"" << kPassNames[i] << "\":" << passSum_[i] / static_cast<double>(passSamples_);
        o << "}";
        return o.str();
    }
    std::string wait_json() const {
        std::ostringstream o;
        o.setf(std::ios::fixed);
        o.precision(3);
        const double n = waitFrames_ ? static_cast<double>(waitFrames_) : 1.0;
        o << "{\"fence\":" << waitMs_[0] / n << ",\"acquire\":0.000,\"present\":" << waitMs_[2] / n << "}";
        return o.str();
    }

    void dump(const char* path, int sceneFrame) {
        wait_idle();
        render(sceneFrame, false, -1.f);
        wait_idle();
        std::vector<uint8_t> px(static_cast<size_t>(width_) * height_ * 4);
        gl.BindFramebuffer(GL_FRAMEBUFFER, fbOffscreen_);
        gl.ReadPixels(0, 0, static_cast<GLsizei>(width_), static_cast<GLsizei>(height_), GL_RGBA, GL_UNSIGNED_BYTE, px.data());
        FILE* f = std::fopen(path, "wb");
        if (!f) throw GpuError(std::string("cannot write ") + path);
        std::fprintf(f, "P6\n%u %u\n255\n", width_, height_);
        std::vector<uint8_t> row(static_cast<size_t>(width_) * 3);
        for (uint32_t y = 0; y < height_; ++y) {  // row 0 is the top row, as in Vulkan
            for (uint32_t x = 0; x < width_; ++x) {
                const uint8_t* p = px.data() + (static_cast<size_t>(y) * width_ + x) * 4;
                row[x * 3] = p[0];
                row[x * 3 + 1] = p[1];
                row[x * 3 + 2] = p[2];
            }
            std::fwrite(row.data(), 1, row.size(), f);
        }
        std::fclose(f);
    }

private:
    struct Frame {
        GLuint ubo[2] = {};  // 0: reflection camera, 1: main camera
        GLuint queries[kStamps] = {};
        GLsync fence = nullptr;
        bool queriesPending = false;
    };
    struct ScenePrograms {
        GLuint program = 0;
        GLint pass = -1, shape = -1;
    };

    GlSession& s_;
    GlObjects& o_;
    uint32_t width_, height_;
    SceneGeometry geo_;
    Frame frames_[kGlFramesInFlight];
    int slot_ = 0;
    double passSum_[kStamps - 1] = {};
    uint64_t passSamples_ = 0;
    double waitMs_[3] = {};
    uint64_t waitFrames_ = 0;

    GLuint shadow_ = 0, reflColor_ = 0, reflDepth_ = 0, hdrColor_ = 0, hdrDepth_ = 0, scatter_ = 0, offscreen_ = 0, dummy_ = 0;
    GLuint bloom_[kBloomLevels] = {};
    uint32_t bloomW_[kBloomLevels] = {}, bloomH_[kBloomLevels] = {};
    GLuint textures_[8] = {};
    GLuint fbShadow_ = 0, fbReflection_ = 0, fbMain_ = 0, fbOffscreen_ = 0;
    GLuint linearSampler_ = 0, pointSampler_ = 0, shadowSampler_ = 0, textureSampler_ = 0;
    ScenePrograms pShadowTerrain_, pShadowMesh_, pShadowBlossom_;
    ScenePrograms pTerrain_, pMesh_, pBlossom_, pBlossomDepth_, pBlossomLit_, pPetal_, pGrass_, pWater_, pSky_;
    GLuint pComposite_ = 0, pBloomDown_ = 0, pBloomUp_ = 0, pVolume_ = 0;
    // Reduced level: the compute passes as full-screen fragment passes.
    GLuint fbScatter_ = 0, fbBloom_[kBloomLevels] = {};
    GLint volumeSize_ = -1, bloomDownSize_ = -1, bloomUpSize_ = -1;
    GLenum sceneColor_ = GL_R11F_G11F_B10F;
    GLint compositeLoc_[7] = {};
    GLint prefilterLoc_ = -1;
    GLuint terrainVao_ = 0, meshVao_ = 0, blossomVao_ = 0, grassVao_ = 0;

    void create_targets() {
        // Same formats as the Vulkan renderer's first choice on every GPU:
        // packed float scene colour, D32F depth, RGBA16F bloom and shafts.
        // ES 3.0 without GL_EXT_color_buffer_float renders the scene in RGBA16F,
        // as Vulkan does on GPUs without packed float targets.
        sceneColor_ = (!s_.info.es || s_.info.colorBufferFloat) ? GL_R11F_G11F_B10F : GL_RGBA16F;
        const GLenum sceneColor = sceneColor_;
        shadow_ = o_.texture(kShadowSize, kShadowSize, GL_DEPTH_COMPONENT32F);
        // Pond reflection at quarter resolution: it is rippled and blurred anyway.
        reflColor_ = o_.texture(width_ / 4, height_ / 4, sceneColor);
        reflDepth_ = o_.texture(width_ / 4, height_ / 4, GL_DEPTH_COMPONENT32F);
        hdrColor_ = o_.texture(width_, height_, sceneColor);
        hdrDepth_ = o_.texture(width_, height_, GL_DEPTH_COMPONENT32F);
        scatter_ = o_.texture(width_ / 4, height_ / 4, GL_RGBA16F);
        offscreen_ = o_.texture(width_, height_, GL_RGBA8);
        dummy_ = o_.texture(1, 1, GL_RGBA8);
        const uint8_t black[4] = {0, 0, 0, 0};
        gl.TexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, black);
        for (int i = 0; i < kBloomLevels; ++i) {
            bloomW_[i] = std::max(1u, width_ >> (i + 1));
            bloomH_[i] = std::max(1u, height_ >> (i + 1));
            bloom_[i] = o_.texture(bloomW_[i], bloomH_[i], GL_RGBA16F);
        }
        fbShadow_ = o_.framebuffer(0, shadow_);
        fbReflection_ = o_.framebuffer(reflColor_, reflDepth_);
        fbMain_ = o_.framebuffer(hdrColor_, hdrDepth_);
        fbOffscreen_ = o_.framebuffer(offscreen_, 0);
        if (s_.reduced) {
            fbScatter_ = o_.framebuffer(scatter_, 0);
            for (int i = 0; i < kBloomLevels; ++i) fbBloom_[i] = o_.framebuffer(bloom_[i], 0);
        }

        linearSampler_ = o_.sampler(GL_LINEAR, GL_LINEAR, GL_CLAMP_TO_EDGE);
        pointSampler_ = o_.sampler(GL_NEAREST, GL_NEAREST, GL_CLAMP_TO_EDGE);
        // Shadow lookups outside the map are lit (white border), as in Vulkan;
        // ES 3.1 without border clamping falls back to edge clamping.
        shadowSampler_ = o_.sampler(GL_LINEAR, GL_LINEAR, s_.info.borderClamp ? GL_CLAMP_TO_BORDER : GL_CLAMP_TO_EDGE);
        if (s_.info.borderClamp) {
            const GLfloat white[4] = {1.f, 1.f, 1.f, 1.f};
            gl.SamplerParameterfv(shadowSampler_, GL_TEXTURE_BORDER_COLOR, white);
        }
        gl.SamplerParameteri(shadowSampler_, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_REF_TO_TEXTURE);
        gl.SamplerParameteri(shadowSampler_, GL_TEXTURE_COMPARE_FUNC, GL_LEQUAL);
        check_gl("render targets");
    }

    void load_textures() {
        const std::vector<PackedTexture> pack = load_texture_pack();
        for (int slot = 0; slot < 8; ++slot) textures_[slot] = upload_packed(o_, find_packed(pack, kSceneTextureOrder[slot]));
        // Trilinear, no anisotropy (identical work on every GPU).
        textureSampler_ = o_.sampler(GL_LINEAR_MIPMAP_LINEAR, GL_LINEAR, GL_REPEAT);
    }

    ScenePrograms scene_program(GLuint p) {
        return {p, gl.GetUniformLocation(p, "P.pass"), gl.GetUniformLocation(p, "P.shape")};
    }

    void create_programs() {
        pTerrain_ = scene_program(o_.graphics(SRC(terrain_vert), SRC(terrain_frag), "terrain"));
        pMesh_ = scene_program(o_.graphics(SRC(mesh_vert), SRC(mesh_frag), "mesh"));
        pBlossom_ = scene_program(o_.graphics(SRC(blossom_vert), SRC(blossom_frag), "blossom"));
        pBlossomDepth_ = scene_program(o_.graphics(SRC(blossom_vert), SRC(blossom_depth_frag), "blossom_depth"));
        pBlossomLit_ = scene_program(o_.graphics(SRC(blossom_vert), SRC(blossom_lit_frag), "blossom_lit"));
        pPetal_ = scene_program(o_.graphics(SRC(petal_vert), SRC(blossom_frag), "petal"));
        pGrass_ = scene_program(o_.graphics(SRC(grass_vert), SRC(grass_frag), "grass"));
        pWater_ = scene_program(o_.graphics(SRC(water_vert), SRC(water_frag), "water"));
        pSky_ = scene_program(o_.graphics(SRC(fullscreen_vert), SRC(sky_frag), "sky"));
        pShadowTerrain_ = scene_program(o_.depth_only(SRC(terrain_vert), "shadow_terrain"));
        pShadowMesh_ = scene_program(o_.depth_only(SRC(mesh_vert), "shadow_mesh"));
        pShadowBlossom_ = scene_program(o_.graphics(SRC(blossom_vert), SRC(blossom_shadow_frag), "shadow_blossom"));
        pComposite_ = o_.graphics(SRC(fullscreen_vert), SRC(composite_frag), "composite");
        const char* names[7] = {"P.encodeSrgb", "P.frame", "P.fps", "P.showFps", "P.targetWidth", "P.targetHeight", "P.rotation"};
        for (int i = 0; i < 7; ++i) compositeLoc_[i] = gl.GetUniformLocation(pComposite_, names[i]);
        if (s_.reduced) {
            pBloomDown_ = o_.graphics(SRC(fullscreen_vert), SRC_GL3(bloom_down_comp), "bloom_down");
            pBloomUp_ = o_.graphics(SRC(fullscreen_vert), SRC_GL3(bloom_up_comp), "bloom_up");
            pVolume_ = o_.graphics(SRC(fullscreen_vert), SRC_GL3(volumetric_comp), "volumetric");
            volumeSize_ = gl.GetUniformLocation(pVolume_, "ins_targetSize");
            bloomDownSize_ = gl.GetUniformLocation(pBloomDown_, "ins_targetSize");
            bloomUpSize_ = gl.GetUniformLocation(pBloomUp_, "ins_targetSize");
        } else {
            pBloomDown_ = o_.compute(SRC_FULL(bloom_down_comp), "bloom_down");
            pBloomUp_ = o_.compute(SRC_FULL(bloom_up_comp), "bloom_up");
            pVolume_ = o_.compute(SRC_FULL(volumetric_comp), "volumetric");
        }
        prefilterLoc_ = gl.GetUniformLocation(pBloomDown_, "P.prefilter");
    }

    void attrib(GLuint loc, GLint size, GLsizei stride, size_t offset, bool instanced) {
        gl.EnableVertexAttribArray(loc);
        gl.VertexAttribPointer(loc, size, GL_FLOAT, 0, stride, reinterpret_cast<const void*>(offset));
        gl.VertexAttribDivisor(loc, instanced ? 1 : 0);
    }

    void upload_geometry() {
        terrainVao_ = o_.vertex_array();
        gl.BindVertexArray(terrainVao_);
        o_.buffer(GL_ARRAY_BUFFER, geo_.terrainVertices.size() * sizeof(TerrainVertex), geo_.terrainVertices.data());
        o_.buffer(GL_ELEMENT_ARRAY_BUFFER, geo_.terrainIndices.size() * sizeof(uint32_t), geo_.terrainIndices.data());
        attrib(0, 3, sizeof(TerrainVertex), 0, false);
        attrib(1, 3, sizeof(TerrainVertex), 12, false);

        meshVao_ = o_.vertex_array();
        gl.BindVertexArray(meshVao_);
        o_.buffer(GL_ARRAY_BUFFER, geo_.meshVertices.size() * sizeof(MeshVertex), geo_.meshVertices.data());
        o_.buffer(GL_ELEMENT_ARRAY_BUFFER, geo_.meshIndices.size() * sizeof(uint32_t), geo_.meshIndices.data());
        attrib(0, 3, sizeof(MeshVertex), 0, false);
        attrib(1, 3, sizeof(MeshVertex), 12, false);
        attrib(2, 2, sizeof(MeshVertex), 24, false);
        attrib(3, 1, sizeof(MeshVertex), 32, false);

        blossomVao_ = o_.vertex_array();
        gl.BindVertexArray(blossomVao_);
        o_.buffer(GL_ARRAY_BUFFER, geo_.blossoms.size() * sizeof(BlossomInstance), geo_.blossoms.data());
        attrib(0, 4, sizeof(BlossomInstance), 0, true);
        attrib(1, 4, sizeof(BlossomInstance), 16, true);
        attrib(2, 4, sizeof(BlossomInstance), 32, true);

        grassVao_ = o_.vertex_array();
        gl.BindVertexArray(grassVao_);
        o_.buffer(GL_ARRAY_BUFFER, geo_.grass.size() * sizeof(GrassInstance), geo_.grass.data());
        attrib(0, 4, sizeof(GrassInstance), 0, true);
        attrib(1, 4, sizeof(GrassInstance), 16, true);
        gl.BindVertexArray(0);
        check_gl("geometry upload");
    }

    void stamp(Frame& f, int index) {
        if (s_.info.timerQueries) gl.QueryCounter(f.queries[index], GL_TIMESTAMP);
    }
    void collect_timestamps(Frame& f) {
        if (!f.queriesPending) return;
        f.queriesPending = false;
        GLint disjoint = 0;
        if (s_.info.es) gl.GetIntegerv(GL_GPU_DISJOINT_EXT, &disjoint);
        uint64_t t[kStamps];
        for (int i = 0; i < kStamps; ++i) gl.GetQueryObjectui64v(f.queries[i], GL_QUERY_RESULT, &t[i]);
        if (disjoint) return;  // clocks changed meanwhile: the sample is meaningless
        for (int i = 0; i < kStamps - 1; ++i) passSum_[i] += static_cast<double>(t[i + 1] - t[i]) * 1e-6;
        ++passSamples_;
    }

    // Descriptor set 0 of the scene: UBO + shadow map + reflection + 8 textures.
    void bind_scene_set(int view) {
        gl.BindBufferBase(GL_UNIFORM_BUFFER, 0, frames_[slot_].ubo[view]);
        bind_texture(1, shadow_, shadowSampler_);
        bind_texture(2, view == 0 ? dummy_ : reflColor_, linearSampler_);
        for (GLuint t = 0; t < 8; ++t) bind_texture(3 + t, textures_[t], textureSampler_);
    }
    void use(const ScenePrograms& p, int pass, int shape, const Raster& r) {
        gl.UseProgram(p.program);
        gl.Uniform1i(p.pass, pass);
        gl.Uniform1i(p.shape, shape);
        apply(r);
    }
    void draw_terrain(const ScenePrograms& p, int pass, const Raster& r) {
        use(p, pass, 0, r);
        gl.BindVertexArray(terrainVao_);
        gl.DrawElements(GL_TRIANGLES, static_cast<GLsizei>(geo_.terrainIndices.size()), GL_UNSIGNED_INT, nullptr);
    }
    void draw_mesh(const ScenePrograms& p, int pass, const Raster& r) {
        use(p, pass, 0, r);
        gl.BindVertexArray(meshVao_);
        gl.DrawElements(GL_TRIANGLES, static_cast<GLsizei>(geo_.meshIndices.size()), GL_UNSIGNED_INT, nullptr);
    }
    void draw_blossoms(const ScenePrograms& p, int pass, const Raster& r) {
        use(p, pass, 0, r);
        gl.BindVertexArray(blossomVao_);
        gl.DrawArraysInstanced(GL_TRIANGLES, 0, 6, static_cast<GLsizei>(geo_.blossoms.size()));
    }
    void draw_procedural(const ScenePrograms& p, int pass, int shape, const Raster& r, GLsizei verts, GLsizei instances) {
        use(p, pass, shape, r);
        gl.BindVertexArray(s_.emptyVao);
        gl.DrawArraysInstanced(GL_TRIANGLES, 0, verts, instances);
    }
    void image(GLuint unit, GLuint texture, GLenum access) {
        gl.BindImageTexture(unit, texture, 0, 0, 0, access, GL_RGBA16F);
    }

    void record_scene(Frame& f) {
        Raster opaque;
        Raster shadowState;
        shadowState.depthBias = true;
        shadowState.colorWrite = false;

        // 1. Sun shadow map.
        begin_pass(fbShadow_, kShadowSize, kShadowSize, false, true, 1.f);
        bind_scene_set(1);
        draw_terrain(pShadowTerrain_, 0, shadowState);
        draw_mesh(pShadowMesh_, 0, shadowState);
        draw_blossoms(pShadowBlossom_, 0, shadowState);
        stamp(f, 1);

        // 2. Planar reflection for the pond (mirrored camera, quarter resolution).
        begin_pass(fbReflection_, width_ / 4, height_ / 4, true, true, 1.f);
        bind_scene_set(0);
        Raster sky;
        sky.depthWrite = false;
        draw_terrain(pTerrain_, 1, opaque);
        draw_mesh(pMesh_, 1, opaque);
        draw_blossoms(pBlossom_, 1, opaque);
        draw_procedural(pSky_, 1, 0, sky, 3, 1);
        stamp(f, 2);

        // 3. Main HDR pass. Alpha-tested draws (discard) last.
        begin_pass(fbMain_, width_, height_, true, true, 1.f);
        bind_scene_set(1);
        draw_mesh(pMesh_, 2, opaque);
        use(pGrass_, 2, 0, opaque);
        gl.BindVertexArray(grassVao_);
        gl.DrawArraysInstanced(GL_TRIANGLE_STRIP, 0, 5, static_cast<GLsizei>(geo_.grass.size()));
        draw_terrain(pTerrain_, 2, opaque);
        draw_procedural(pWater_, 2, 0, opaque, 6, 1);
        // Flowers: depth-only shape test, then lit once per visible pixel (EQUAL).
        Raster depthOnly;
        depthOnly.colorWrite = false;
        draw_blossoms(pBlossomDepth_, 2, depthOnly);
        Raster lit;
        lit.depthFunc = GL_EQUAL;
        lit.depthWrite = false;
        draw_blossoms(pBlossomLit_, 2, lit);
        draw_procedural(pPetal_, 2, 1, opaque, 6, static_cast<GLsizei>(kPetalCount));
        draw_procedural(pSky_, 2, 0, sky, 3, 1);
        stamp(f, 3);

        if (s_.reduced) {
            record_post_fragment(f);
            return;
        }
        // 4. Sun shafts and bloom (compute).
        gl.UseProgram(pVolume_);
        gl.BindBufferBase(GL_UNIFORM_BUFFER, 0, f.ubo[1]);
        bind_texture(1, shadow_, shadowSampler_);
        bind_texture(2, hdrDepth_, pointSampler_);
        image(3, scatter_, GL_WRITE_ONLY);
        gl.DispatchCompute((width_ / 4 + 7) / 8, (height_ / 4 + 7) / 8, 1);
        stamp(f, 4);
        const GLbitfield computeToRead = GL_TEXTURE_FETCH_BARRIER_BIT | GL_SHADER_IMAGE_ACCESS_BARRIER_BIT;
        gl.UseProgram(pBloomDown_);
        for (int i = 0; i < kBloomLevels; ++i) {
            gl.Uniform1i(prefilterLoc_, i == 0 ? 1 : 0);
            bind_texture(0, i == 0 ? hdrColor_ : bloom_[i - 1], linearSampler_);
            image(1, bloom_[i], GL_WRITE_ONLY);
            gl.DispatchCompute((bloomW_[i] + 7) / 8, (bloomH_[i] + 7) / 8, 1);
            gl.MemoryBarrier(computeToRead);
        }
        gl.UseProgram(pBloomUp_);
        for (int k = 0; k < kBloomLevels - 1; ++k) {
            const int level = kBloomLevels - 2 - k;
            bind_texture(0, bloom_[level + 1], linearSampler_);
            if (s_.info.es) {
                // ES: read-modify-write through a sampler + write-only image.
                image(1, bloom_[level], GL_WRITE_ONLY);
                bind_texture(2, bloom_[level], pointSampler_);
            } else {
                image(1, bloom_[level], GL_READ_WRITE);
            }
            gl.DispatchCompute((bloomW_[level] + 7) / 8, (bloomH_[level] + 7) / 8, 1);
            gl.MemoryBarrier(computeToRead);
        }
        stamp(f, 5);
    }

    // ES 3.0 / GL 3.3: the same shaders as fragment passes, one fragment per
    // output texel (what the compute dispatches cover). Bloom up adds onto the
    // level with ONE/ONE blending instead of reading it back.
    void record_post_fragment(Frame& f) {
        Raster r;
        r.depthTest = r.depthWrite = false;
        gl.BindVertexArray(s_.emptyVao);

        begin_pass(fbScatter_, width_ / 4, height_ / 4, true, false, 0.f);
        apply(r);
        gl.UseProgram(pVolume_);
        gl.Uniform2f(volumeSize_, static_cast<float>(width_ / 4), static_cast<float>(height_ / 4));
        gl.BindBufferBase(GL_UNIFORM_BUFFER, 0, f.ubo[1]);
        bind_texture(1, shadow_, shadowSampler_);
        bind_texture(2, hdrDepth_, pointSampler_);
        gl.DrawArrays(GL_TRIANGLES, 0, 3);
        stamp(f, 4);

        gl.UseProgram(pBloomDown_);
        for (int i = 0; i < kBloomLevels; ++i) {
            begin_pass(fbBloom_[i], bloomW_[i], bloomH_[i], true, false, 0.f);
            apply(r);
            gl.Uniform1i(prefilterLoc_, i == 0 ? 1 : 0);
            gl.Uniform2f(bloomDownSize_, static_cast<float>(bloomW_[i]), static_cast<float>(bloomH_[i]));
            bind_texture(0, i == 0 ? hdrColor_ : bloom_[i - 1], linearSampler_);
            gl.DrawArrays(GL_TRIANGLES, 0, 3);
        }
        Raster add = r;
        add.additive = true;
        gl.UseProgram(pBloomUp_);
        for (int k = 0; k < kBloomLevels - 1; ++k) {
            const int level = kBloomLevels - 2 - k;
            gl.BindFramebuffer(GL_FRAMEBUFFER, fbBloom_[level]);  // keep its contents: no clear
            gl.Viewport(0, 0, static_cast<GLsizei>(bloomW_[level]), static_cast<GLsizei>(bloomH_[level]));
            apply(add);
            gl.Uniform2f(bloomUpSize_, static_cast<float>(bloomW_[level]), static_cast<float>(bloomH_[level]));
            bind_texture(0, bloom_[level + 1], linearSampler_);
            gl.DrawArrays(GL_TRIANGLES, 0, 3);
        }
        stamp(f, 5);
    }

    void record_composite(int frame, float overlayFps) {
        begin_pass(fbOffscreen_, width_, height_, true, false, 1.f);
        Raster r;
        r.depthTest = r.depthWrite = false;
        apply(r);
        gl.UseProgram(pComposite_);
        gl.BindVertexArray(s_.emptyVao);
        bind_texture(0, hdrColor_, linearSampler_);
        bind_texture(1, bloom_[0], linearSampler_);
        bind_texture(2, scatter_, linearSampler_);
        gl.Uniform1i(compositeLoc_[0], 1);  // the RGBA8 target is linear: encode sRGB in the shader
        gl.Uniform1i(compositeLoc_[1], frame);
        gl.Uniform1f(compositeLoc_[2], overlayFps);
        gl.Uniform1i(compositeLoc_[3], overlayFps >= 0.f ? 1 : 0);
        gl.Uniform1f(compositeLoc_[4], static_cast<float>(width_));
        gl.Uniform1f(compositeLoc_[5], static_cast<float>(height_));
        gl.Uniform1i(compositeLoc_[6], 0);
        gl.DrawArrays(GL_TRIANGLES, 0, 3);
    }
};

std::string run_gl_scene(int width, int height, int warmupMs, int durationMs, bool onscreen, void* native,
                         const char* dumpPath, bool reduced) {
    g_progress = 0;
    g_cancel = false;
    clamp_scene_args(width, height, warmupMs, durationMs);
    GlSession session(onscreen, native, width, height, reduced);
    std::string result;
    {
        GlSakuraRenderer renderer(session, static_cast<uint32_t>(width), static_cast<uint32_t>(height));
        uint64_t n = 0;
        bool closed = false;
        const auto runStart = Clock::now();
        auto overlayStart = runStart;
        uint64_t overlayFrames = 0;
        float overlayFps = 0.f;
        auto frame = [&]() {
            if (onscreen && !session.ctx->pump()) {
                closed = true;
                return false;
            }
            const auto now = Clock::now();
            const double elapsed = std::chrono::duration<double>(now - runStart).count();
            ++overlayFrames;
            const double window = std::chrono::duration<double>(now - overlayStart).count();
            if (window >= 0.5) {
                overlayFps = static_cast<float>(overlayFrames / window);
                overlayFrames = 0;
                overlayStart = now;
            }
            renderer.render(scene_frame_for(n++, onscreen, elapsed), onscreen, onscreen ? overlayFps : -1.f);
            return true;
        };

        const auto warmStart = Clock::now();
        const auto warmEnd = warmStart + std::chrono::milliseconds(warmupMs);
        const double totalMs = warmupMs + durationMs;
        while (Clock::now() < warmEnd && !g_cancel) {
            if (!frame()) break;
            g_progress = static_cast<int>(1000.0 * std::chrono::duration<double, std::milli>(Clock::now() - warmStart).count() / totalMs);
        }
        renderer.wait_idle();
        renderer.reset_timing();
        n = 0;
        uint64_t frames = 0;
        const auto start = Clock::now();
        const auto end = start + std::chrono::milliseconds(durationMs);
        while (!closed && !g_cancel && Clock::now() < end) {
            if (!frame()) break;
            ++frames;
            g_progress = static_cast<int>(1000.0 * (warmupMs + std::chrono::duration<double, std::milli>(Clock::now() - start).count()) / totalMs);
        }
        renderer.wait_idle();
        renderer.collect_pending();
        const double seconds = std::chrono::duration<double>(Clock::now() - start).count();
        check_gl("Sakura scene");
        if (dumpPath && dumpPath[0]) renderer.dump(dumpPath, kDumpFrame);
        g_progress = 1000;

        const bool cancelled = g_cancel.load();
        const double fps = seconds > 0.0 ? static_cast<double>(frames) / seconds : 0.0;
        std::ostringstream o;
        o.setf(std::ios::fixed);
        o.precision(3);
        o << "{\"ok\":" << ((!closed && !cancelled && frames > 0) ? "true" : "false")
          << ",\"test\":\"sakura\",\"api\":\"" << api_id(session.reduced) << "\",\"scoreVersion\":\""
          << score_version(session.reduced) << "\""
          << ",\"glVersion\":\"" << json_escape(session.info.version) << "\""
          << ",\"mode\":\"" << (onscreen ? "onscreen" : "offscreen") << "\""
          << ",\"comparable\":" << (onscreen ? "false" : "true")
          << ",\"presentMode\":\"" << (onscreen ? "swap_interval_0" : "none") << "\""
          << ",\"width\":" << width << ",\"height\":" << height
          << ",\"warmupMs\":" << warmupMs << ",\"durationMs\":" << durationMs
          << ",\"frames\":" << frames << ",\"seconds\":" << seconds << ",\"fps\":" << fps
          << ",\"throughput\":" << fps << ",\"unit\":\"frames/s\",\"name\":\"Sakura scene\""
          << ",\"frameTimeMs\":" << (fps > 0 ? 1000.0 / fps : 0.0)
          << ",\"sceneColorFormat\":\"" << renderer.scene_color_format() << "\""
          << ",\"passMs\":" << renderer.pass_json()
          << ",\"cpuWaitMs\":" << (onscreen ? renderer.wait_json() : std::string("{}"))
          << ",\"blossoms\":" << renderer.blossom_count() << ",\"grassBlades\":" << renderer.grass_count()
          << ",\"fallingPetals\":" << kPetalCount << ",\"meshTriangles\":" << renderer.triangle_count()
          << ",\"device\":" << gl_device_json(session.info)
          << ",\"error\":\"" << (closed ? "window_closed" : (cancelled ? "cancelled" : "")) << "\"}";
        result = o.str();
    }
    return result;
}

} // namespace

std::string gl_get_info(bool reduced) {
    GlSession session(false, nullptr, 64, 64, reduced);
    const GlInfo& i = session.info;
    std::ostringstream o;
    o << "{\"ok\":true,\"api\":\"" << api_id(reduced) << "\",\"context\":\"" << (i.es ? "OpenGL ES" : "OpenGL core") << "\""
      << ",\"reduced\":" << (reduced ? "true" : "false")
      << ",\"platform\":\"" << session.ctx->platform() << "\""
      << ",\"glVersion\":\"" << json_escape(i.version) << "\",\"defaultDevice\":0,\"devices\":[" << gl_device_json(i) << "]}";
    return o.str();
}

std::string gl_run_scene(int device, int width, int height, int warmupMs, int durationMs, bool onscreen,
                         void* nativeWindow, const char* dumpPath, bool reduced) {
    (void)device;  // OpenGL runs on the device its context gets
    return run_gl_scene(width, height, warmupMs, durationMs, onscreen, nativeWindow, dumpPath, reduced);
}

std::string gl_run_synthetic(int test, int device, int warmupMs, int durationMs, bool reduced) {
    (void)device;
    return run_gl_synthetic(test, warmupMs, durationMs, reduced);
}

} // namespace insgpu

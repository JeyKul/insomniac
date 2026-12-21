// OpenGL backend, part 1: GL/EGL/WGL definitions, the runtime function
// loader and the contexts. Included by gl_engine.cpp inside namespace insgpu.
//
// Nothing here links against a GL library: libEGL/libGLESv3 (Android),
// libEGL + libOpenGL/libGL/libGLESv2 (Linux) and opengl32.dll (Windows) are
// opened at run time, so the binaries start on machines without OpenGL and the
// Windows exe keeps importing only Windows 7 system DLLs.

// ---------------------------------------------------------------- GL types and constants

using GLenum = unsigned int;
using GLuint = unsigned int;
using GLint = int;
using GLsizei = int;
using GLboolean = unsigned char;
using GLfloat = float;
using GLbitfield = unsigned int;
using GLubyte = unsigned char;
using GLchar = char;
using GLsizeiptr = std::ptrdiff_t;
using GLintptr = std::ptrdiff_t;
using GLuint64 = uint64_t;
using GLint64 = int64_t;
using GLsync = struct __GLsync*;

constexpr GLbitfield GL_DEPTH_BUFFER_BIT = 0x00000100, GL_COLOR_BUFFER_BIT = 0x00004000;
constexpr GLenum GL_TRIANGLES = 0x0004, GL_TRIANGLE_STRIP = 0x0005;
constexpr GLenum GL_UNSIGNED_BYTE = 0x1401, GL_UNSIGNED_INT = 0x1405, GL_FLOAT = 0x1406;
constexpr GLenum GL_TEXTURE_2D = 0x0DE1, GL_TEXTURE0 = 0x84C0;
constexpr GLenum GL_TEXTURE_MAG_FILTER = 0x2800, GL_TEXTURE_MIN_FILTER = 0x2801;
constexpr GLenum GL_TEXTURE_WRAP_S = 0x2802, GL_TEXTURE_WRAP_T = 0x2803, GL_TEXTURE_WRAP_R = 0x8072;
constexpr GLenum GL_TEXTURE_MIN_LOD = 0x813A, GL_TEXTURE_MAX_LOD = 0x813B, GL_TEXTURE_BORDER_COLOR = 0x1004;
constexpr GLenum GL_TEXTURE_COMPARE_MODE = 0x884C, GL_TEXTURE_COMPARE_FUNC = 0x884D, GL_COMPARE_REF_TO_TEXTURE = 0x884E;
constexpr GLint GL_NEAREST = 0x2600, GL_LINEAR = 0x2601, GL_LINEAR_MIPMAP_LINEAR = 0x2703;
constexpr GLint GL_REPEAT = 0x2901, GL_CLAMP_TO_EDGE = 0x812F, GL_CLAMP_TO_BORDER = 0x812D;
constexpr GLenum GL_LESS = 0x0201, GL_EQUAL = 0x0202, GL_LEQUAL = 0x0203;
constexpr GLenum GL_RGBA8 = 0x8058, GL_SRGB8_ALPHA8 = 0x8C43, GL_RG8 = 0x822B, GL_RGBA16F = 0x881A;
constexpr GLenum GL_R11F_G11F_B10F = 0x8C3A, GL_DEPTH_COMPONENT32F = 0x8CAC;
constexpr GLenum GL_RGBA = 0x1908, GL_RG = 0x8227;
constexpr GLenum GL_UNPACK_ALIGNMENT = 0x0CF5, GL_PACK_ALIGNMENT = 0x0D05;
constexpr GLenum GL_FRAMEBUFFER = 0x8D40, GL_READ_FRAMEBUFFER = 0x8CA8, GL_DRAW_FRAMEBUFFER = 0x8CA9;
constexpr GLenum GL_COLOR_ATTACHMENT0 = 0x8CE0, GL_DEPTH_ATTACHMENT = 0x8D00, GL_FRAMEBUFFER_COMPLETE = 0x8CD5;
constexpr GLenum GL_NONE = 0, GL_BACK = 0x0405;
constexpr GLenum GL_ARRAY_BUFFER = 0x8892, GL_ELEMENT_ARRAY_BUFFER = 0x8893, GL_UNIFORM_BUFFER = 0x8A11;
constexpr GLenum GL_SHADER_STORAGE_BUFFER = 0x90D2, GL_STATIC_DRAW = 0x88E4, GL_DYNAMIC_DRAW = 0x88E8;
constexpr GLenum GL_VERTEX_SHADER = 0x8B31, GL_FRAGMENT_SHADER = 0x8B30, GL_COMPUTE_SHADER = 0x91B9;
constexpr GLenum GL_COMPILE_STATUS = 0x8B81, GL_LINK_STATUS = 0x8B82, GL_INFO_LOG_LENGTH = 0x8B84;
constexpr GLenum GL_DEPTH_TEST = 0x0B71, GL_BLEND = 0x0BE2, GL_POLYGON_OFFSET_FILL = 0x8037, GL_CULL_FACE = 0x0B44;
constexpr GLenum GL_SCISSOR_TEST = 0x0C11, GL_DITHER = 0x0BD0, GL_FRAMEBUFFER_SRGB = 0x8DB9;
constexpr GLenum GL_ONE = 1, GL_CW = 0x0900;
constexpr GLenum GL_WRITE_ONLY = 0x88B9, GL_READ_WRITE = 0x88BA;
constexpr GLbitfield GL_UNIFORM_BARRIER_BIT = 0x00000004, GL_TEXTURE_FETCH_BARRIER_BIT = 0x00000008;
constexpr GLbitfield GL_SHADER_IMAGE_ACCESS_BARRIER_BIT = 0x00000020, GL_FRAMEBUFFER_BARRIER_BIT = 0x00000400;
constexpr GLbitfield GL_SHADER_STORAGE_BARRIER_BIT = 0x00002000;
constexpr GLenum GL_SYNC_GPU_COMMANDS_COMPLETE = 0x9117, GL_ALREADY_SIGNALED = 0x911A, GL_CONDITION_SATISFIED = 0x911C;
constexpr GLenum GL_WAIT_FAILED = 0x911D;
constexpr GLbitfield GL_SYNC_FLUSH_COMMANDS_BIT = 0x00000001;
constexpr GLenum GL_TIMESTAMP = 0x8E28, GL_QUERY_RESULT = 0x8866, GL_GPU_DISJOINT_EXT = 0x8FBB;
constexpr GLenum GL_VENDOR = 0x1F00, GL_RENDERER = 0x1F01, GL_VERSION = 0x1F02, GL_SHADING_LANGUAGE_VERSION = 0x8B8C;
constexpr GLenum GL_EXTENSIONS = 0x1F03, GL_NUM_EXTENSIONS = 0x821D, GL_MAJOR_VERSION = 0x821B, GL_MINOR_VERSION = 0x821C;
constexpr GLenum GL_MAX_COMPUTE_WORK_GROUP_INVOCATIONS = 0x90EB;
constexpr GLenum GL_NO_ERROR = 0, GL_OUT_OF_MEMORY = 0x0505;
constexpr GLenum GL_RGB = 0x1907, GL_DEPTH_COMPONENT = 0x1902, GL_HALF_FLOAT = 0x140B;
constexpr GLenum GL_UNSIGNED_INT_10F_11F_11F_REV = 0x8C3B, GL_TEXTURE_MAX_LEVEL = 0x813D;
constexpr GLuint GL_INVALID_INDEX = 0xFFFFFFFFu;

#if defined(_WIN32)
#define INSGL_API APIENTRY
#else
#define INSGL_API
#endif

// Every GL entry point the backend uses. Optional ones (timer queries,
// invalidation) may stay null.
#define INSGL_FUNCTIONS(X)                                                                                         \
    X(const GLubyte*, GetString, (GLenum))                                                                       \
    X(const GLubyte*, GetStringi, (GLenum, GLuint))                                                              \
    X(void, GetIntegerv, (GLenum, GLint*))                                                                        \
    X(GLenum, GetError, ())                                                                                       \
    X(void, Enable, (GLenum))                                                                                     \
    X(void, Disable, (GLenum))                                                                                    \
    X(void, Viewport, (GLint, GLint, GLsizei, GLsizei))                                                           \
    X(void, ClearColor, (GLfloat, GLfloat, GLfloat, GLfloat))                                                     \
    X(void, Clear, (GLbitfield))                                                                                  \
    X(void, ColorMask, (GLboolean, GLboolean, GLboolean, GLboolean))                                              \
    X(void, DepthMask, (GLboolean))                                                                               \
    X(void, DepthFunc, (GLenum))                                                                                  \
    X(void, BlendFunc, (GLenum, GLenum))                                                                          \
    X(void, PolygonOffset, (GLfloat, GLfloat))                                                                    \
    X(void, FrontFace, (GLenum))                                                                                  \
    X(void, Finish, ())                                                                                           \
    X(void, Flush, ())                                                                                            \
    X(void, PixelStorei, (GLenum, GLint))                                                                         \
    X(void, GenTextures, (GLsizei, GLuint*))                                                                      \
    X(void, DeleteTextures, (GLsizei, const GLuint*))                                                             \
    X(void, BindTexture, (GLenum, GLuint))                                                                        \
    X(void, ActiveTexture, (GLenum))                                                                              \
    X(void, TexImage2D, (GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void*))            \
    X(void, TexSubImage2D, (GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, const void*))          \
    X(void, TexParameteri, (GLenum, GLenum, GLint))                                                               \
    X(void, GenSamplers, (GLsizei, GLuint*))                                                                      \
    X(void, DeleteSamplers, (GLsizei, const GLuint*))                                                             \
    X(void, BindSampler, (GLuint, GLuint))                                                                        \
    X(void, SamplerParameteri, (GLuint, GLenum, GLint))                                                           \
    X(void, SamplerParameterf, (GLuint, GLenum, GLfloat))                                                         \
    X(void, SamplerParameterfv, (GLuint, GLenum, const GLfloat*))                                                 \
    X(void, GenFramebuffers, (GLsizei, GLuint*))                                                                  \
    X(void, DeleteFramebuffers, (GLsizei, const GLuint*))                                                         \
    X(void, BindFramebuffer, (GLenum, GLuint))                                                                    \
    X(void, FramebufferTexture2D, (GLenum, GLenum, GLenum, GLuint, GLint))                                        \
    X(GLenum, CheckFramebufferStatus, (GLenum))                                                                   \
    X(void, DrawBuffers, (GLsizei, const GLenum*))                                                                \
    X(void, ReadBuffer, (GLenum))                                                                                 \
    X(void, BlitFramebuffer, (GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield, GLenum))        \
    X(void, ReadPixels, (GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void*))                                  \
    X(void, GenBuffers, (GLsizei, GLuint*))                                                                       \
    X(void, DeleteBuffers, (GLsizei, const GLuint*))                                                              \
    X(void, BindBuffer, (GLenum, GLuint))                                                                         \
    X(void, BufferData, (GLenum, GLsizeiptr, const void*, GLenum))                                                \
    X(void, BufferSubData, (GLenum, GLintptr, GLsizeiptr, const void*))                                           \
    X(void, BindBufferBase, (GLenum, GLuint, GLuint))                                                             \
    X(void, GenVertexArrays, (GLsizei, GLuint*))                                                                  \
    X(void, DeleteVertexArrays, (GLsizei, const GLuint*))                                                         \
    X(void, BindVertexArray, (GLuint))                                                                            \
    X(void, EnableVertexAttribArray, (GLuint))                                                                    \
    X(void, VertexAttribPointer, (GLuint, GLint, GLenum, GLboolean, GLsizei, const void*))                        \
    X(void, VertexAttribDivisor, (GLuint, GLuint))                                                                \
    X(GLuint, CreateShader, (GLenum))                                                                             \
    X(void, ShaderSource, (GLuint, GLsizei, const GLchar* const*, const GLint*))                                  \
    X(void, CompileShader, (GLuint))                                                                              \
    X(void, GetShaderiv, (GLuint, GLenum, GLint*))                                                                \
    X(void, GetShaderInfoLog, (GLuint, GLsizei, GLsizei*, GLchar*))                                               \
    X(void, DeleteShader, (GLuint))                                                                               \
    X(GLuint, CreateProgram, ())                                                                                  \
    X(void, AttachShader, (GLuint, GLuint))                                                                       \
    X(void, LinkProgram, (GLuint))                                                                                \
    X(void, GetProgramiv, (GLuint, GLenum, GLint*))                                                               \
    X(void, GetProgramInfoLog, (GLuint, GLsizei, GLsizei*, GLchar*))                                              \
    X(void, DeleteProgram, (GLuint))                                                                              \
    X(void, UseProgram, (GLuint))                                                                                 \
    X(GLint, GetUniformLocation, (GLuint, const GLchar*))                                                         \
    X(void, Uniform1i, (GLint, GLint))                                                                            \
    X(void, Uniform1ui, (GLint, GLuint))                                                                          \
    X(void, Uniform1f, (GLint, GLfloat))                                                                          \
    X(void, Uniform2f, (GLint, GLfloat, GLfloat))                                                                 \
    X(void, DrawArrays, (GLenum, GLint, GLsizei))                                                                 \
    X(void, DrawArraysInstanced, (GLenum, GLint, GLsizei, GLsizei))                                               \
    X(void, DrawElements, (GLenum, GLsizei, GLenum, const void*))                                                 \
    X(void, DrawElementsInstanced, (GLenum, GLsizei, GLenum, const void*, GLsizei))                               \
    X(GLuint, GetUniformBlockIndex, (GLuint, const GLchar*))                                                       \
    X(void, UniformBlockBinding, (GLuint, GLuint, GLuint))                                                        \
    X(GLsync, FenceSync, (GLenum, GLbitfield))                                                                    \
    X(GLenum, ClientWaitSync, (GLsync, GLbitfield, GLuint64))                                                     \
    X(void, DeleteSync, (GLsync))                                                                                 \
    X(void, GenQueries, (GLsizei, GLuint*))                                                                       \
    X(void, DeleteQueries, (GLsizei, const GLuint*))

// Optional: absent on OpenGL 3.3 / ES 3.0 (compute, texture storage, float clear
// depth) or extensions (timer queries, invalidation). Full mode requires the
// compute ones (require_capabilities).
#define INSGL_OPTIONAL(X)                                                                                          \
    X(void, TexStorage2D, (GLenum, GLsizei, GLenum, GLsizei, GLsizei))                                            \
    X(void, ClearDepthf, (GLfloat))                                                                               \
    X(void, ClearDepth, (double))                                                                                 \
    X(void, DispatchCompute, (GLuint, GLuint, GLuint))                                                            \
    X(void, MemoryBarrier, (GLbitfield))                                                                          \
    X(void, BindImageTexture, (GLuint, GLuint, GLint, GLboolean, GLint, GLenum, GLenum))                          \
    X(void, InvalidateFramebuffer, (GLenum, GLsizei, const GLenum*))                                              \
    X(void, QueryCounter, (GLuint, GLenum))                                                                       \
    X(void, GetQueryObjectui64v, (GLuint, GLenum, GLuint64*))

struct GlFunctions {
#define INSGL_DECLARE(ret, name, args) ret(INSGL_API* name) args = nullptr;
    INSGL_FUNCTIONS(INSGL_DECLARE)
    INSGL_OPTIONAL(INSGL_DECLARE)
#undef INSGL_DECLARE
};

// One context per run, current on the calling thread; `gl` is its table.
GlFunctions gl;

// ---------------------------------------------------------------- dynamic libraries

#if defined(_WIN32)
using LibHandle = HMODULE;
LibHandle lib_open(const char* name) { return LoadLibraryA(name); }
void* lib_sym(LibHandle h, const char* name) { return h ? reinterpret_cast<void*>(GetProcAddress(h, name)) : nullptr; }
void lib_close(LibHandle h) { if (h) FreeLibrary(h); }
#else
using LibHandle = void*;
LibHandle lib_open(const char* name) { return dlopen(name, RTLD_NOW | RTLD_LOCAL); }
void* lib_sym(LibHandle h, const char* name) { return h ? dlsym(h, name) : nullptr; }
void lib_close(LibHandle h) { if (h) dlclose(h); }
#endif

// ---------------------------------------------------------------- contexts

struct GlContext {
    bool es = false;
    virtual ~GlContext() = default;
    virtual void* proc(const char* name) = 0;
    virtual void swap() {}
    virtual bool pump() { return true; }  // false once the user closed the window
    virtual void drawable_size(int& w, int& h) = 0;
    virtual const char* platform() const = 0;  // "egl", "wgl"
};

void load_functions(GlContext& ctx) {
    gl = GlFunctions{};
    std::string missing;
    // Core entry points may also exist under an extension suffix (ES 3.1
    // drivers expose timer queries only as EXT).
    auto find = [&](const char* base) -> void* {
        const std::string name = std::string("gl") + base;
        if (void* p = ctx.proc(name.c_str())) return p;
        for (const char* suffix : {"EXT", "ARB", "OES"})
            if (void* p = ctx.proc((name + suffix).c_str())) return p;
        return nullptr;
    };
#define INSGL_LOAD(ret, name, args)                                                \
    gl.name = reinterpret_cast<ret(INSGL_API*) args>(find(#name));                 \
    if (!gl.name) missing += std::string(missing.empty() ? "" : ", ") + "gl" #name;
    INSGL_FUNCTIONS(INSGL_LOAD)
#undef INSGL_LOAD
#define INSGL_LOAD_OPTIONAL(ret, name, args) gl.name = reinterpret_cast<ret(INSGL_API*) args>(find(#name));
    INSGL_OPTIONAL(INSGL_LOAD_OPTIONAL)
#undef INSGL_LOAD_OPTIONAL
    if (!missing.empty()) throw GpuError("the OpenGL driver lacks " + missing);
}

#if !defined(_WIN32)
// ---- EGL (Android, Linux)
using EGLDisplay = void*;
using EGLConfig = void*;
using EGLContext = void*;
using EGLSurface = void*;
using EGLint = int32_t;
using EGLBoolean = unsigned int;
using EGLenum = unsigned int;
constexpr EGLint EGL_NONE = 0x3038, EGL_SURFACE_TYPE = 0x3033, EGL_PBUFFER_BIT = 0x0001, EGL_WINDOW_BIT = 0x0004;
constexpr EGLint EGL_RENDERABLE_TYPE = 0x3040, EGL_OPENGL_ES3_BIT = 0x0040, EGL_OPENGL_BIT = 0x0008;
constexpr EGLint EGL_RED_SIZE = 0x3024, EGL_GREEN_SIZE = 0x3023, EGL_BLUE_SIZE = 0x3022, EGL_ALPHA_SIZE = 0x3021;
constexpr EGLint EGL_WIDTH = 0x3057, EGL_HEIGHT = 0x3056;
constexpr EGLint EGL_CONTEXT_MAJOR_VERSION = 0x3098, EGL_CONTEXT_MINOR_VERSION = 0x30FB;
constexpr EGLint EGL_CONTEXT_OPENGL_PROFILE_MASK = 0x30FD, EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT = 0x1;
constexpr EGLenum EGL_OPENGL_ES_API = 0x30A0, EGL_OPENGL_API = 0x30A2;
constexpr EGLint EGL_EXTENSIONS = 0x3055, EGL_SUCCESS = 0x3000;

struct EglContext : GlContext {
    LibHandle egl = nullptr, glLib = nullptr;
    EGLDisplay dpy = nullptr;
    EGLContext ctx = nullptr;
    EGLSurface surface = nullptr;
    EGLDisplay (*GetDisplay)(void*) = nullptr;
    EGLBoolean (*Initialize)(EGLDisplay, EGLint*, EGLint*) = nullptr;
    EGLBoolean (*Terminate)(EGLDisplay) = nullptr;
    EGLBoolean (*BindAPI)(EGLenum) = nullptr;
    EGLBoolean (*ChooseConfig)(EGLDisplay, const EGLint*, EGLConfig*, EGLint, EGLint*) = nullptr;
    EGLContext (*CreateContext)(EGLDisplay, EGLConfig, EGLContext, const EGLint*) = nullptr;
    EGLBoolean (*DestroyContext)(EGLDisplay, EGLContext) = nullptr;
    EGLSurface (*CreatePbufferSurface)(EGLDisplay, EGLConfig, const EGLint*) = nullptr;
    EGLSurface (*CreateWindowSurface)(EGLDisplay, EGLConfig, uintptr_t, const EGLint*) = nullptr;
    EGLBoolean (*DestroySurface)(EGLDisplay, EGLSurface) = nullptr;
    EGLBoolean (*MakeCurrent)(EGLDisplay, EGLSurface, EGLSurface, EGLContext) = nullptr;
    EGLBoolean (*SwapBuffers)(EGLDisplay, EGLSurface) = nullptr;
    EGLBoolean (*SwapInterval)(EGLDisplay, EGLint) = nullptr;
    EGLBoolean (*QuerySurface)(EGLDisplay, EGLSurface, EGLint, EGLint*) = nullptr;
    void* (*GetProcAddress)(const char*) = nullptr;
    EGLint (*GetError)() = nullptr;
    const char* (*QueryString)(EGLDisplay, EGLint) = nullptr;
#if defined(__linux__) && !defined(__ANDROID__)
    // Onscreen on Linux: an X11 window (works on XWayland too).
    LibHandle x11 = nullptr;
    void* xdpy = nullptr;
    unsigned long xwin = 0;
    unsigned long deleteAtom = 0;
    bool closed = false;
#endif

    template <typename T>
    void sym(T& fn, const char* name) {
        fn = reinterpret_cast<T>(lib_sym(egl, name));
        if (!fn) throw GpuError(std::string("libEGL lacks ") + name);
    }

    bool reduced = false;  // OpenGL 3.3 core / ES 3.0 instead of 4.3 / ES 3.1

    EglContext(bool onscreen, void* nativeWindow, int width, int height, bool reducedLevel) : reduced(reducedLevel) {
#if defined(__ANDROID__)
        egl = lib_open("libEGL.so");
#else
        egl = lib_open("libEGL.so.1");
        if (!egl) egl = lib_open("libEGL.so");
#endif
        if (!egl) throw GpuError("OpenGL needs EGL (libEGL not found)");
        sym(GetDisplay, "eglGetDisplay");
        sym(Initialize, "eglInitialize");
        sym(Terminate, "eglTerminate");
        sym(BindAPI, "eglBindAPI");
        sym(ChooseConfig, "eglChooseConfig");
        sym(CreateContext, "eglCreateContext");
        sym(DestroyContext, "eglDestroyContext");
        sym(CreatePbufferSurface, "eglCreatePbufferSurface");
        sym(CreateWindowSurface, "eglCreateWindowSurface");
        sym(DestroySurface, "eglDestroySurface");
        sym(MakeCurrent, "eglMakeCurrent");
        sym(SwapBuffers, "eglSwapBuffers");
        sym(SwapInterval, "eglSwapInterval");
        sym(QuerySurface, "eglQuerySurface");
        sym(GetProcAddress, "eglGetProcAddress");
        sym(GetError, "eglGetError");
        sym(QueryString, "eglQueryString");

        uintptr_t window = 0;
        void* nativeDisplay = nullptr;
#if defined(__ANDROID__)
        (void)width;
        (void)height;
        if (onscreen) {
            if (!nativeWindow) throw GpuError("onscreen mode on Android needs an ANativeWindow");
            window = reinterpret_cast<uintptr_t>(nativeWindow);
        }
#else
        (void)nativeWindow;
        if (onscreen) {
            open_x11_window(width, height);
            nativeDisplay = xdpy;
            window = xwin;
        }
#endif
        dpy = GetDisplay(nativeDisplay);
        if (!dpy || !Initialize(dpy, nullptr, nullptr)) throw GpuError("eglInitialize failed");

        // Desktop Linux: OpenGL 4.3 (or 3.3) core first, then OpenGL ES (ARM
        // boards, drivers without desktop GL). Android: OpenGL ES only. The ES
        // version is checked after creation (an ES 3 context is the highest 3.x).
        std::string errors;
#if !defined(__ANDROID__)
        if (try_create(false, onscreen, window, errors)) return;
#endif
        if (try_create(true, onscreen, window, errors)) return;
        throw GpuError("no usable OpenGL context: " + errors);
    }

    bool try_create(bool wantEs, bool onscreen, uintptr_t window, std::string& errors) {
        if (!BindAPI(wantEs ? EGL_OPENGL_ES_API : EGL_OPENGL_API)) {
            errors += wantEs ? "[ES API unavailable] " : "[GL API unavailable] ";
            return false;
        }
        const EGLint configAttrs[] = {EGL_RENDERABLE_TYPE, wantEs ? EGL_OPENGL_ES3_BIT : EGL_OPENGL_BIT,
                                      EGL_SURFACE_TYPE, onscreen ? EGL_WINDOW_BIT : EGL_PBUFFER_BIT,
                                      EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_NONE};
        EGLConfig config = nullptr;
        EGLint count = 0;
        bool surfaceless = false;
        if (!ChooseConfig(dpy, configAttrs, &config, 1, &count) || count < 1) {
            if (onscreen) {
                errors += wantEs ? "[no ES 3 window config] " : "[no GL window config] ";
                return false;
            }
            // No pbuffer configs (some Mesa setups): render without a surface.
            const EGLint anyAttrs[] = {EGL_RENDERABLE_TYPE, wantEs ? EGL_OPENGL_ES3_BIT : EGL_OPENGL_BIT, EGL_NONE};
            if (!ChooseConfig(dpy, anyAttrs, &config, 1, &count) || count < 1) {
                errors += wantEs ? "[no ES 3 config] " : "[no GL config] ";
                return false;
            }
            surfaceless = true;
        }
        const EGLint esAttrs[] = {EGL_CONTEXT_MAJOR_VERSION, 3, EGL_NONE};
        const EGLint glAttrs[] = {EGL_CONTEXT_MAJOR_VERSION, reduced ? 3 : 4, EGL_CONTEXT_MINOR_VERSION, 3,
                                  EGL_CONTEXT_OPENGL_PROFILE_MASK, EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT, EGL_NONE};
        ctx = CreateContext(dpy, config, nullptr, wantEs ? esAttrs : glAttrs);
        if (!ctx) {
            errors += std::string(wantEs ? "[ES 3 context: " : (reduced ? "[GL 3.3 core context: " : "[GL 4.3 core context: ")) + "EGL error 0x" +
                      hex(GetError()) + "] ";
            return false;
        }
        if (onscreen) {
            surface = CreateWindowSurface(dpy, config, window, nullptr);
        } else if (!surfaceless) {
            const EGLint pb[] = {EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE};
            surface = CreatePbufferSurface(dpy, config, pb);
        }
        if (onscreen && !surface) {
            DestroyContext(dpy, ctx);
            ctx = nullptr;
            errors += "[window surface: EGL error 0x" + hex(GetError()) + "] ";
            return false;
        }
        if (!MakeCurrent(dpy, surface, surface, ctx)) {
            if (surface) DestroySurface(dpy, surface);
            DestroyContext(dpy, ctx);
            surface = ctx = nullptr;
            errors += "[eglMakeCurrent: EGL error 0x" + hex(GetError()) + "] ";
            return false;
        }
        es = wantEs;
#if defined(__ANDROID__)
        glLib = lib_open("libGLESv3.so");
#else
        glLib = wantEs ? lib_open("libGLESv2.so.2") : lib_open("libOpenGL.so.0");
        if (!glLib && !wantEs) glLib = lib_open("libGL.so.1");
#endif
        if (onscreen) SwapInterval(dpy, 0);  // like Vulkan's immediate/mailbox present
        return true;
    }

    static std::string hex(EGLint v) {
        char buf[16];
        std::snprintf(buf, sizeof(buf), "%04X", static_cast<unsigned>(v));
        return buf;
    }

    ~EglContext() override {
        if (dpy) {
            MakeCurrent(dpy, nullptr, nullptr, nullptr);
            if (surface) DestroySurface(dpy, surface);
            if (ctx) DestroyContext(dpy, ctx);
            Terminate(dpy);
        }
#if defined(__linux__) && !defined(__ANDROID__)
        close_x11_window();
#endif
        lib_close(glLib);
        lib_close(egl);
    }

    void* proc(const char* name) override {
        if (void* p = lib_sym(glLib, name)) return p;
        return GetProcAddress(name);
    }
    void swap() override { SwapBuffers(dpy, surface); }
    void drawable_size(int& w, int& h) override {
        EGLint ew = 0, eh = 0;
        if (surface) {
            QuerySurface(dpy, surface, EGL_WIDTH, &ew);
            QuerySurface(dpy, surface, EGL_HEIGHT, &eh);
        }
        w = ew;
        h = eh;
    }
    const char* platform() const override { return "egl"; }

#if defined(__linux__) && !defined(__ANDROID__)
    // Minimal Xlib declarations; libX11 is opened at run time.
    struct XClientMessage {
        int type;
        unsigned long serial;
        int sendEvent;
        void* display;
        unsigned long window;
        unsigned long messageType;
        int format;
        long data[5];
    };
    union XEventBuf {
        int type;
        XClientMessage client;
        long pad[24];
    };
    void* (*XOpenDisplay)(const char*) = nullptr;
    int (*XCloseDisplay)(void*) = nullptr;
    int (*XDefaultScreen)(void*) = nullptr;
    unsigned long (*XRootWindow)(void*, int) = nullptr;
    unsigned long (*XBlackPixel)(void*, int) = nullptr;
    unsigned long (*XCreateSimpleWindow)(void*, unsigned long, int, int, unsigned, unsigned, unsigned, unsigned long,
                                         unsigned long) = nullptr;
    int (*XDestroyWindow)(void*, unsigned long) = nullptr;
    int (*XStoreName)(void*, unsigned long, const char*) = nullptr;
    int (*XMapWindow)(void*, unsigned long) = nullptr;
    unsigned long (*XInternAtom)(void*, const char*, int) = nullptr;
    int (*XSetWMProtocols)(void*, unsigned long, unsigned long*, int) = nullptr;
    int (*XPending)(void*) = nullptr;
    int (*XNextEvent)(void*, XEventBuf*) = nullptr;
    int (*XFlush)(void*) = nullptr;

    template <typename T>
    void xsym(T& fn, const char* name) {
        fn = reinterpret_cast<T>(lib_sym(x11, name));
        if (!fn) throw GpuError(std::string("libX11 lacks ") + name);
    }
    void open_x11_window(int w, int h) {
        x11 = lib_open("libX11.so.6");
        if (!x11) throw GpuError("onscreen mode needs an X11/XWayland display (libX11.so.6 not found)");
        xsym(XOpenDisplay, "XOpenDisplay");
        xsym(XCloseDisplay, "XCloseDisplay");
        xsym(XDefaultScreen, "XDefaultScreen");
        xsym(XRootWindow, "XRootWindow");
        xsym(XBlackPixel, "XBlackPixel");
        xsym(XCreateSimpleWindow, "XCreateSimpleWindow");
        xsym(XDestroyWindow, "XDestroyWindow");
        xsym(XStoreName, "XStoreName");
        xsym(XMapWindow, "XMapWindow");
        xsym(XInternAtom, "XInternAtom");
        xsym(XSetWMProtocols, "XSetWMProtocols");
        xsym(XPending, "XPending");
        xsym(XNextEvent, "XNextEvent");
        xsym(XFlush, "XFlush");
        xdpy = XOpenDisplay(nullptr);
        if (!xdpy) throw GpuError("cannot connect to the X server (is DISPLAY set?)");
        const int screen = XDefaultScreen(xdpy);
        xwin = XCreateSimpleWindow(xdpy, XRootWindow(xdpy, screen), 0, 0, static_cast<unsigned>(w),
                                   static_cast<unsigned>(h), 0, XBlackPixel(xdpy, screen), XBlackPixel(xdpy, screen));
        XStoreName(xdpy, xwin, "Insomniac GPU - Sakura (OpenGL)");
        deleteAtom = XInternAtom(xdpy, "WM_DELETE_WINDOW", 0);
        XSetWMProtocols(xdpy, xwin, &deleteAtom, 1);
        XMapWindow(xdpy, xwin);
        XFlush(xdpy);
    }
    void close_x11_window() {
        if (xdpy) {
            if (xwin) XDestroyWindow(xdpy, xwin);
            XCloseDisplay(xdpy);
        }
        lib_close(x11);
    }
    bool pump() override {
        if (!xdpy) return true;
        constexpr int kClientMessage = 33;
        while (XPending(xdpy) > 0) {
            XEventBuf e{};
            XNextEvent(xdpy, &e);
            if (e.type == kClientMessage && static_cast<unsigned long>(e.client.data[0]) == deleteAtom) closed = true;
        }
        return !closed;
    }
#endif
};
#endif

#if defined(_WIN32)
// ---- WGL (Windows): OpenGL 4.3 core on a window (hidden when offscreen).
struct WglContext : GlContext {
    HMODULE opengl = nullptr;
    HWND hwnd = nullptr;
    HDC hdc = nullptr;
    HGLRC rc = nullptr;
    using CreateContextFn = HGLRC(WINAPI*)(HDC);
    using DeleteContextFn = BOOL(WINAPI*)(HGLRC);
    using MakeCurrentFn = BOOL(WINAPI*)(HDC, HGLRC);
    using GetProcAddressFn = PROC(WINAPI*)(LPCSTR);
    using CreateContextAttribsFn = HGLRC(WINAPI*)(HDC, HGLRC, const int*);
    using SwapIntervalFn = BOOL(WINAPI*)(int);
    CreateContextFn wglCreateContext_ = nullptr;
    DeleteContextFn wglDeleteContext_ = nullptr;
    MakeCurrentFn wglMakeCurrent_ = nullptr;
    GetProcAddressFn wglGetProcAddress_ = nullptr;

    static bool& closed() {
        static bool value = false;
        return value;
    }
    static LRESULT CALLBACK wndproc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
        if (msg == WM_CLOSE) {
            closed() = true;
            return 0;
        }
        return DefWindowProcW(h, msg, wp, lp);
    }

    WglContext(bool onscreen, int width, int height, bool reduced) {
        closed() = false;
        opengl = LoadLibraryW(L"opengl32.dll");
        if (!opengl) throw GpuError("opengl32.dll not found");
        wglCreateContext_ = reinterpret_cast<CreateContextFn>(reinterpret_cast<void*>(GetProcAddress(opengl, "wglCreateContext")));
        wglDeleteContext_ = reinterpret_cast<DeleteContextFn>(reinterpret_cast<void*>(GetProcAddress(opengl, "wglDeleteContext")));
        wglMakeCurrent_ = reinterpret_cast<MakeCurrentFn>(reinterpret_cast<void*>(GetProcAddress(opengl, "wglMakeCurrent")));
        wglGetProcAddress_ = reinterpret_cast<GetProcAddressFn>(reinterpret_cast<void*>(GetProcAddress(opengl, "wglGetProcAddress")));
        if (!wglCreateContext_ || !wglDeleteContext_ || !wglMakeCurrent_ || !wglGetProcAddress_)
            throw GpuError("opengl32.dll is incomplete");

        WNDCLASSW wc{};
        wc.style = CS_OWNDC;
        wc.lpfnWndProc = wndproc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));  // IDC_ARROW
        wc.lpszClassName = L"InsomniacGlWindow";
        RegisterClassW(&wc);
        RECT r{0, 0, width, height};
        AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
        hwnd = CreateWindowExW(0, wc.lpszClassName, L"Insomniac GPU · Sakura (OpenGL)",
                               WS_OVERLAPPEDWINDOW | (onscreen ? WS_VISIBLE : 0), CW_USEDEFAULT, CW_USEDEFAULT,
                               r.right - r.left, r.bottom - r.top, nullptr, nullptr, wc.hInstance, nullptr);
        if (!hwnd) throw GpuError("could not create a window");
        hdc = GetDC(hwnd);
        PIXELFORMATDESCRIPTOR pfd{};
        pfd.nSize = sizeof(pfd);
        pfd.nVersion = 1;
        pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
        pfd.iPixelType = PFD_TYPE_RGBA;
        pfd.cColorBits = 32;
        pfd.iLayerType = PFD_MAIN_PLANE;
        const int format = ChoosePixelFormat(hdc, &pfd);
        if (!format || !SetPixelFormat(hdc, format, &pfd)) throw GpuError("no OpenGL pixel format");
        HGLRC legacy = wglCreateContext_(hdc);
        if (!legacy || !wglMakeCurrent_(hdc, legacy)) throw GpuError("wglCreateContext failed (no OpenGL driver?)");
        auto createAttribs = reinterpret_cast<CreateContextAttribsFn>(
            reinterpret_cast<void*>(wglGetProcAddress_("wglCreateContextAttribsARB")));
        if (createAttribs) {
            const int attrs[] = {0x2091, reduced ? 3 : 4, 0x2092, 3,  // WGL_CONTEXT_MAJOR/MINOR_VERSION_ARB
                                 0x9126, 0x1, 0};          // WGL_CONTEXT_PROFILE_MASK_ARB: core
            rc = createAttribs(hdc, nullptr, attrs);
        }
        wglMakeCurrent_(nullptr, nullptr);
        wglDeleteContext_(legacy);
        if (!rc) throw GpuError(reduced ? "the OpenGL driver does not offer OpenGL 3.3" : "the OpenGL driver does not offer OpenGL 4.3");
        if (!wglMakeCurrent_(hdc, rc)) throw GpuError("wglMakeCurrent failed");
        if (onscreen) {
            auto swapInterval = reinterpret_cast<SwapIntervalFn>(
                reinterpret_cast<void*>(wglGetProcAddress_("wglSwapIntervalEXT")));
            if (swapInterval) swapInterval(0);
        }
    }
    ~WglContext() override {
        if (wglMakeCurrent_) wglMakeCurrent_(nullptr, nullptr);
        if (rc) wglDeleteContext_(rc);
        if (hdc) ReleaseDC(hwnd, hdc);
        if (hwnd) DestroyWindow(hwnd);
        if (opengl) FreeLibrary(opengl);
    }
    void* proc(const char* name) override {
        void* p = reinterpret_cast<void*>(wglGetProcAddress_(name));
        const auto v = reinterpret_cast<intptr_t>(p);
        if (v == 0 || v == 1 || v == 2 || v == 3 || v == -1) p = reinterpret_cast<void*>(GetProcAddress(opengl, name));
        return p;
    }
    void swap() override { SwapBuffers(hdc); }
    bool pump() override {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        return !closed();
    }
    void drawable_size(int& w, int& h) override {
        RECT r{};
        GetClientRect(hwnd, &r);
        w = r.right - r.left;
        h = r.bottom - r.top;
    }
    const char* platform() const override { return "wgl"; }
};
#endif

std::unique_ptr<GlContext> make_context(bool onscreen, void* nativeWindow, int width, int height, bool reduced) {
    std::unique_ptr<GlContext> ctx;
#if defined(_WIN32)
    (void)nativeWindow;
    ctx = std::make_unique<WglContext>(onscreen, width, height, reduced);
#elif defined(__ANDROID__) || defined(__linux__)
    ctx = std::make_unique<EglContext>(onscreen, nativeWindow, width, height, reduced);
#else
    (void)onscreen; (void)nativeWindow; (void)width; (void)height; (void)reduced;
    throw GpuError("OpenGL is not supported on this platform");
#endif
    load_functions(*ctx);
    return ctx;
}

// ---------------------------------------------------------------- capabilities

struct GlInfo {
    std::string vendor, renderer, version, glsl;
    int major = 0, minor = 0;
    bool es = false;
    bool colorBufferFloat = false;  // RGBA16F / R11F_G11F_B10F render targets
    bool colorBufferHalfFloat = false;  // RGBA16F render targets (ES 3.0 extension)
    bool borderClamp = false;
    bool timerQueries = false;
    int maxComputeInvocations = 0;
};

// True if a 4x4 texture of this format can be a complete colour attachment.
bool renderable(GLenum format) {
    GLuint tex = 0, fbo = 0;
    gl.GenTextures(1, &tex);
    gl.BindTexture(GL_TEXTURE_2D, tex);
    GLenum fmt = GL_RGBA, type = GL_HALF_FLOAT;
    if (format == GL_R11F_G11F_B10F) { fmt = GL_RGB; type = GL_UNSIGNED_INT_10F_11F_11F_REV; }
    gl.TexImage2D(GL_TEXTURE_2D, 0, static_cast<GLint>(format), 4, 4, 0, fmt, type, nullptr);
    gl.GenFramebuffers(1, &fbo);
    gl.BindFramebuffer(GL_FRAMEBUFFER, fbo);
    gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    const bool ok = gl.GetError() == GL_NO_ERROR && gl.CheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
    gl.DeleteFramebuffers(1, &fbo);
    gl.DeleteTextures(1, &tex);
    while (gl.GetError() != GL_NO_ERROR) {}
    return ok;
}

GlInfo query_info(const GlContext& ctx) {
    GlInfo i;
    auto str = [](GLenum e) {
        const GLubyte* s = gl.GetString(e);
        return s ? std::string(reinterpret_cast<const char*>(s)) : std::string();
    };
    i.vendor = str(GL_VENDOR);
    i.renderer = str(GL_RENDERER);
    i.version = str(GL_VERSION);
    i.glsl = str(GL_SHADING_LANGUAGE_VERSION);
    i.es = ctx.es;
    gl.GetIntegerv(GL_MAJOR_VERSION, &i.major);
    gl.GetIntegerv(GL_MINOR_VERSION, &i.minor);
    GLint n = 0;
    gl.GetIntegerv(GL_NUM_EXTENSIONS, &n);
    for (GLint k = 0; k < n; ++k) {
        const GLubyte* e = gl.GetStringi(GL_EXTENSIONS, static_cast<GLuint>(k));
        if (!e) continue;
        const std::string ext(reinterpret_cast<const char*>(e));
        if (ext == "GL_EXT_color_buffer_float") i.colorBufferFloat = true;
        if (ext == "GL_EXT_color_buffer_half_float") i.colorBufferHalfFloat = true;
        if (ext == "GL_EXT_texture_border_clamp" || ext == "GL_OES_texture_border_clamp") i.borderClamp = true;
        if (ext == "GL_EXT_disjoint_timer_query" || ext == "GL_ARB_timer_query") i.timerQueries = true;
    }
    const int version = i.major * 10 + i.minor;
    if (!i.es) {
        i.colorBufferFloat = i.borderClamp = true;
        if (version >= 33) i.timerQueries = true;
    } else if (version >= 32) {
        i.colorBufferFloat = i.borderClamp = true;
    }
    i.colorBufferHalfFloat = i.colorBufferHalfFloat || i.colorBufferFloat;
    // Some ES 3.0 drivers render to float targets without listing the
    // extensions: ask the driver instead of trusting the extension string.
    if (i.es) {
        if (!i.colorBufferFloat) i.colorBufferFloat = renderable(GL_R11F_G11F_B10F) && renderable(GL_RGBA16F);
        if (!i.colorBufferHalfFloat) i.colorBufferHalfFloat = renderable(GL_RGBA16F);
    }
    i.timerQueries = i.timerQueries && gl.QueryCounter && gl.GetQueryObjectui64v;
    gl.GetIntegerv(GL_MAX_COMPUTE_WORK_GROUP_INVOCATIONS, &i.maxComputeInvocations);
    while (gl.GetError() != GL_NO_ERROR) {}
    return i;
}

void require_capabilities(const GlInfo& i, bool reduced) {
    const int version = i.major * 10 + i.minor;
    if (reduced) {
        if (i.es && version < 30) throw GpuError("needs OpenGL ES 3.0 (driver offers " + i.version + ")");
        if (!i.es && version < 33) throw GpuError("needs OpenGL 3.3 (driver offers " + i.version + ")");
        if (!i.colorBufferHalfFloat)
            throw GpuError("the driver cannot render to half-float targets (GL_EXT_color_buffer_half_float)");
        return;
    }
    if (i.es && version < 31) throw GpuError("needs OpenGL ES 3.1 (driver offers " + i.version + "); try OpenGL ES 3.0");
    if (!i.es && version < 43) throw GpuError("needs OpenGL 4.3 (driver offers " + i.version + "); try OpenGL 3.3");
    if (!i.colorBufferFloat) throw GpuError("the driver cannot render to float targets (GL_EXT_color_buffer_float)");
    if (!gl.DispatchCompute || !gl.MemoryBarrier || !gl.BindImageTexture || !gl.TexStorage2D || !gl.ClearDepthf)
        throw GpuError("the driver lacks OpenGL 4.3 / ES 3.1 entry points");
    if (i.maxComputeInvocations < 256) throw GpuError("compute work groups of 256 are not supported");
}

std::string gl_device_json(const GlInfo& i) {
    std::ostringstream o;
    o << "{\"index\":0,\"name\":\"" << json_escape(i.renderer) << "\",\"type\":\"other\""
      << ",\"vendor\":\"" << json_escape(i.vendor) << "\""
      << ",\"apiVersion\":\"" << (i.es ? "ES " : "") << i.major << "." << i.minor << "\""
      << ",\"driverName\":\"" << json_escape(i.vendor) << "\",\"driverInfo\":\"" << json_escape(i.version) << "\""
      << ",\"shadingLanguage\":\"" << json_escape(i.glsl) << "\"}";
    return o.str();
}

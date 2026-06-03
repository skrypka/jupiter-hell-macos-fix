/* =============================================================================
 * jh_gl41_shim.c
 *
 * Jupiter Hell 1.9 (Steam, "Nova" engine) GL 4.3 -> GL 4.1 translation shim
 * for macOS (Apple "4.1 Metal - 90.5"), x86_64 under Rosetta 2.
 *
 * Injected via:
 *     DYLD_INSERT_LIBRARIES=.../jh_gl41_shim.dylib  .../jh_mac
 *
 * ---------------------------------------------------------------------------
 * HOOK MODEL (the only two interpose points + one resolver choke point)
 * ---------------------------------------------------------------------------
 *  1. We interpose dlsym() (via __DATA,__interpose). When the engine looks up
 *     "glXGetProcAddress" (a Linux/GLX API that does NOT exist on macOS) we
 *     return our resolver gl_get_proc. The engine then calls gl_get_proc("glXxx")
 *     for EVERY GL entry point. That is the single choke point where we hand
 *     back a WRAPPER instead of the real (or NULL) pointer.
 *  2. We interpose SDL_GL_SetAttribute to clamp the requested context from
 *     4.3 -> 4.1 core (minor 3 -> 1), which yields a valid Apple 4.1 context.
 *
 *  gl_get_proc(name):
 *     - First asks each component whether it owns `name` (returns a wrapper).
 *     - Otherwise resolves the REAL function via
 *         dlsym(dlopen("/System/Library/Frameworks/OpenGL.framework/OpenGL"),name)
 *     - If the real function is NULL (genuinely absent on 4.1) AND no component
 *       emulates it, we return a logged no-op stub so the engine's resolve loop
 *       never gets a NULL it might crash dereferencing.
 *
 * ---------------------------------------------------------------------------
 * GROUND TRUTH measured on this machine (dlsym into OpenGL.framework, x86_64):
 *   PRESENT (usable real fall-through):
 *     glDrawElementsInstancedBaseVertex, glDrawArraysInstanced,
 *     glVertexAttribPointer/IPointer/LPointer, glTexBuffer, glBindBufferBase,
 *     glBindBufferRange, glUniformBlockBinding, glGetUniformBlockIndex,
 *     glVertexAttribDivisor, glGetBufferSubData, glProgramUniform1i,
 *     glDrawElementsIndirect, glDrawArraysIndirect, glGen/Bind/DeleteVertexArrays,
 *     glEnable/DisableVertexAttribArray, glGetVertexAttribiv/Pointerv, etc.
 *   ABSENT (NULL -> emulate or stub):
 *     glTexBufferRange                       (C: texel-base fallback)
 *     glMultiDrawElementsIndirect/Arrays     (Component A)
 *     glDrawElements/ArraysInstancedBase*    (Component A)
 *     glVertexAttribFormat/IFormat/LFormat   (Component B)
 *     glVertexAttribBinding                  (Component B)
 *     glBindVertexBuffer(s)                  (Component B)
 *     glVertexBindingDivisor                 (Component B)
 *     glVertexArrayBindingDivisor            (Component B)
 *
 *   IMPORTANT consequence: because glProgramUniform1i IS present and avoids the
 *   glUseProgram save/restore dance, components C and D use it for sampler-unit
 *   binding. Because glTexBufferRange is ABSENT, component C uses its
 *   texel-base fallback for any non-zero range offset.
 *
 * ---------------------------------------------------------------------------
 * FOUR EMULATION COMPONENTS (integrated below, in dependency order):
 *   A  base_instance + multi_draw_indirect : draw-time pointer sliding.
 *   B  vertex_attrib_binding               : eager fuse of separate-format VAO model.
 *   C  SSBO -> TBO (samplerBuffer+texelFetch): GLSL rewrite + glBindBufferBase view.
 *   D  binding strip + post-link replay + #version 430->410.
 *
 *   A and B SHARE ONE per-VAO attribute table (see "SHARED VAO STATE"). That is
 *   the load-bearing integration decision: B fuses the 4.3 separate-format model
 *   down into the same VaoState rows that A reads to slide instanced attributes
 *   for base_instance. When the engine instead uses the classic
 *   glVertexAttribPointer path, A's own tracking fills the same rows. Either way
 *   there is exactly one source of truth per (vao,attrib).
 *
 *   glShaderSource text pipeline order (owned by D, calls into C):
 *     1. version 430 -> 410 core            (D)
 *     2. strip #extension GL_KHR_vulkan_glsl (D, shared)
 *     3. SSBO 'buffer' blocks -> TBO accessors (C)
 *     4. strip layout(binding=N) + capture   (D)  <- LAST, sees C's TBO samplers
 *
 * Pure C. clang -arch x86_64 -dynamiclib. No C++.
 * =============================================================================
 */

#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <stdarg.h>
#include <ctype.h>
#include <dlfcn.h>

/* ============================================================================
 * 0. LOGGING
 * ========================================================================== */
static FILE *g_log;
static void shim_log(const char *fmt, ...)
{
    if (!g_log) {
        /* JH_SHIM_LOG overrides; default to a stable path next to the user's HOME. */
        const char *p = getenv("JH_SHIM_LOG");
        if (!p) p = "/tmp/jh_gl41_shim.log";
        g_log = fopen(p, "a");
        if (!g_log) g_log = stderr;
        fprintf(g_log, "\n==== jh_gl41_shim loaded ====\n");
        fflush(g_log);
    }
    va_list ap; va_start(ap, fmt);
    vfprintf(g_log, fmt, ap);
    va_end(ap);
    fputc('\n', g_log);
    fflush(g_log);
}

/* ============================================================================
 * 1. MINIMAL GL TYPEDEFS / ENUMS  (avoid pulling a full gl3.h; match the ABI)
 * ========================================================================== */
typedef unsigned int   GLenum;
typedef unsigned char  GLboolean;
typedef unsigned int   GLbitfield;
typedef unsigned int   GLuint;
typedef int            GLint;
typedef int            GLsizei;
typedef char           GLchar;
typedef ptrdiff_t      GLintptr;
typedef ptrdiff_t      GLsizeiptr;
typedef void           GLvoid;

#define GL_FALSE 0
#define GL_TRUE  1

#define GL_BYTE                          0x1400
#define GL_UNSIGNED_BYTE                 0x1401
#define GL_SHORT                         0x1402
#define GL_UNSIGNED_SHORT                0x1403
#define GL_INT                           0x1404
#define GL_UNSIGNED_INT                  0x1405
#define GL_FLOAT                         0x1406
#define GL_HALF_FLOAT                    0x140B
#define GL_DOUBLE                        0x140A

#define GL_ARRAY_BUFFER                  0x8892
#define GL_ELEMENT_ARRAY_BUFFER          0x8893
#define GL_ARRAY_BUFFER_BINDING          0x8894
#define GL_VERTEX_ARRAY_BINDING          0x85B5
#define GL_DRAW_INDIRECT_BUFFER          0x8F3F
#define GL_DRAW_INDIRECT_BUFFER_BINDING  0x8F43

#define GL_UNIFORM_BUFFER                0x8A11
#define GL_SHADER_STORAGE_BUFFER         0x90D2
#define GL_TEXTURE_BUFFER                0x8C2A
#define GL_RGBA32F                       0x8814
#define GL_TEXTURE0                      0x84C0
#define GL_ACTIVE_TEXTURE                0x84E0
#define GL_TEXTURE_BUFFER_OFFSET_ALIGNMENT 0x919F
#define GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS 0x8B4D

#define GL_VERTEX_ATTRIB_ARRAY_ENABLED        0x8622
#define GL_VERTEX_ATTRIB_ARRAY_SIZE           0x8623
#define GL_VERTEX_ATTRIB_ARRAY_STRIDE         0x8624
#define GL_VERTEX_ATTRIB_ARRAY_TYPE           0x8625
#define GL_VERTEX_ATTRIB_ARRAY_NORMALIZED     0x886A
#define GL_VERTEX_ATTRIB_ARRAY_DIVISOR        0x88FE
#define GL_VERTEX_ATTRIB_ARRAY_INTEGER        0x88FD
#define GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING 0x889F
#define GL_VERTEX_ATTRIB_ARRAY_POINTER        0x8645

#define GL_COMPILE_STATUS   0x8B81
#define GL_LINK_STATUS      0x8B82
#define GL_INFO_LOG_LENGTH  0x8B84
#define GL_CURRENT_PROGRAM  0x8B8D
#define GL_VERTEX_SHADER    0x8B31
#define GL_FRAGMENT_SHADER  0x8B30
#define GL_INVALID_INDEX    0xFFFFFFFFu

/* limits measured on this machine */
#define MAX_ATTRIBS   16     /* GL_MAX_VERTEX_ATTRIBS */
#define MAX_BINDINGS  16     /* slots; one per attrib is ample for this engine */

/* ============================================================================
 * 2. THE RESOLVER (gl_get_proc) FORWARD DECL + REAL-FUNCTION CACHE
 *
 *  Every component obtains real entry points through gl_get_proc(name). Because
 *  components register wrappers, gl_get_proc must NOT recurse into a wrapper
 *  when a component asks for the REAL function. We therefore expose
 *  gl_get_real(name) which bypasses component dispatch and goes straight to the
 *  framework dlsym. Components call gl_get_real for their forwarding pointers.
 * ========================================================================== */
void *gl_get_proc(const char *name);   /* public: returned to engine via dlsym hook */
static void *gl_get_real(const char *name);  /* bypass: straight framework symbol */
static int is_ident_c(int c);          /* fwd: identifier char [A-Za-z0-9_] */

/* ============================================================================
 * 3. SHARED VAO STATE  (Components A + B both read/write this single table)
 *
 *  This is the unified per-(vao,attrib) row. B's "fuse" populates the resolved*
 *  fields from the separate-format model; A's classic-path tracking populates
 *  the same fields directly. A reads resolvedStride/resolvedBuffer/offset/etc.
 *  to slide instanced attributes for base_instance emulation.
 * ========================================================================== */
typedef enum { FMT_FLOAT = 0, FMT_INT = 1, FMT_LONG = 2 } FmtClass;

typedef struct {
    /* declared attribute format */
    GLboolean enabled;
    GLboolean hasFormat;     /* a Format or Pointer call has been seen */
    FmtClass  fmtClass;      /* dispatch class: float / integer / long */
    GLint     size;          /* 1..4 (or GL_BGRA) */
    GLenum    type;          /* GL_FLOAT, GL_UNSIGNED_INT, ... */
    GLboolean normalized;    /* meaningful only for FMT_FLOAT */
    GLuint    relativeOffset;/* B model: byte offset within the binding slot */
    GLuint    bindingIndex;  /* B model: which binding slot feeds this attrib */

    /* RESOLVED concrete state (the single source of truth A consumes) */
    GLuint    resolvedBuffer;      /* GL buffer object the attrib reads from */
    GLintptr  resolvedBaseOffset;  /* byte offset of element 0 within that buffer */
    GLsizei   resolvedStride;      /* byte stride; never 0 (tightly-packed resolved) */
    GLuint    resolvedDivisor;     /* 0 = per-vertex, >0 = instanced */
    GLboolean resolvedValid;       /* true once both format + buffer are known */
} AttribRow;

typedef struct {
    GLuint   buffer;
    GLintptr offset;
    GLsizei  stride;
    GLuint   divisor;
    GLboolean hasBuffer;
} BindingRow;

typedef struct VaoState {
    GLuint     name;
    int        used;
    AttribRow  attr[MAX_ATTRIBS];
    BindingRow bind[MAX_BINDINGS];
} VaoState;

/* open-addressing hash table of VAO name -> state (engine creates a few dozen) */
#define VAO_TABLE_CAP 1024
static VaoState g_vaos[VAO_TABLE_CAP];
static GLuint   g_current_vao = 0;
static GLuint   g_array_buffer = 0;   /* shadow of GL_ARRAY_BUFFER binding */

static unsigned vao_hash(GLuint n) { return (n * 2654435761u) & (VAO_TABLE_CAP - 1); }

static VaoState *vao_lookup(GLuint name)
{
    unsigned i = vao_hash(name);
    for (unsigned p = 0; p < VAO_TABLE_CAP; ++p) {
        VaoState *s = &g_vaos[(i + p) & (VAO_TABLE_CAP - 1)];
        if (s->used && s->name == name) return s;
        if (!s->used) return NULL;
    }
    return NULL;
}
static VaoState *vao_insert(GLuint name)
{
    VaoState *e = vao_lookup(name);
    if (e) return e;
    unsigned i = vao_hash(name);
    for (unsigned p = 0; p < VAO_TABLE_CAP; ++p) {
        VaoState *s = &g_vaos[(i + p) & (VAO_TABLE_CAP - 1)];
        if (!s->used) { memset(s, 0, sizeof(*s)); s->used = 1; s->name = name; return s; }
    }
    return NULL; /* table full; should never happen for this engine */
}
static VaoState *vao_current(void)
{
    VaoState *v = vao_lookup(g_current_vao);
    if (!v) v = vao_insert(g_current_vao);
    return v;
}

/* GL component size for resolving tightly-packed (stride==0) attributes */
static GLsizei gl_type_size(GLenum t)
{
    switch (t) {
        case GL_BYTE: case GL_UNSIGNED_BYTE:                 return 1;
        case GL_SHORT: case GL_UNSIGNED_SHORT: case GL_HALF_FLOAT: return 2;
        case GL_INT: case GL_UNSIGNED_INT: case GL_FLOAT:    return 4;
        case GL_DOUBLE:                                      return 8;
        default:                                             return 4;
    }
}

/* ============================================================================
 * 4. REAL-FUNCTION POINTER CACHE  (resolved lazily, shared by all components)
 * ========================================================================== */
typedef void   (*PFN_vap)(GLuint,GLint,GLenum,GLboolean,GLsizei,const void*);
typedef void   (*PFN_vaip)(GLuint,GLint,GLenum,GLsizei,const void*);
typedef void   (*PFN_valp)(GLuint,GLint,GLenum,GLsizei,const void*);
typedef void   (*PFN_vad)(GLuint,GLuint);
typedef void   (*PFN_bindbuf)(GLenum,GLuint);
typedef void   (*PFN_getintv)(GLenum,GLint*);
typedef void   (*PFN_getbufsub)(GLenum,GLintptr,GLsizeiptr,void*);
typedef void   (*PFN_getbufparam)(GLenum,GLenum,GLint*);
typedef void   (*PFN_getvaiv)(GLuint,GLenum,GLint*);
typedef void   (*PFN_getvapv)(GLuint,GLenum,void**);
typedef void   (*PFN_deia)(GLenum,GLsizei,GLenum,const void*,GLsizei,GLint); /* DrawElementsInstancedBaseVertex */
typedef void   (*PFN_dai)(GLenum,GLint,GLsizei,GLsizei);                     /* DrawArraysInstanced */
typedef void   (*PFN_bindvao)(GLuint);
typedef void   (*PFN_gentex)(GLsizei,GLuint*);
typedef void   (*PFN_acttex)(GLenum);
typedef void   (*PFN_bindtex)(GLenum,GLuint);
typedef void   (*PFN_texbuf)(GLenum,GLenum,GLuint);
typedef void   (*PFN_texbufrange)(GLenum,GLenum,GLuint,GLintptr,GLsizeiptr);
typedef void   (*PFN_bindbufbase)(GLenum,GLuint,GLuint);
typedef void   (*PFN_bindbufrange)(GLenum,GLuint,GLuint,GLintptr,GLsizeiptr);
typedef GLint  (*PFN_getuniloc)(GLuint,const GLchar*);
typedef GLuint (*PFN_getublkidx)(GLuint,const GLchar*);
typedef void   (*PFN_ublkbind)(GLuint,GLuint,GLuint);
typedef void   (*PFN_uniform1i)(GLint,GLint);
typedef void   (*PFN_proguniform1i)(GLuint,GLint,GLint);
typedef void   (*PFN_useprog)(GLuint);
typedef void   (*PFN_getprogiv)(GLuint,GLenum,GLint*);

typedef GLuint (*PFN_createshader)(GLenum);
typedef void   (*PFN_deleteshader)(GLuint);
typedef void   (*PFN_shadersource)(GLuint,GLsizei,const GLchar*const*,const GLint*);
typedef void   (*PFN_compileshader)(GLuint);
typedef void   (*PFN_getshaderiv)(GLuint,GLenum,GLint*);
typedef void   (*PFN_getshaderlog)(GLuint,GLsizei,GLsizei*,GLchar*);
typedef GLuint (*PFN_createprogram)(void);
typedef void   (*PFN_deleteprogram)(GLuint);
typedef void   (*PFN_attachshader)(GLuint,GLuint);
typedef void   (*PFN_detachshader)(GLuint,GLuint);
typedef void   (*PFN_linkprogram)(GLuint);
typedef void   (*PFN_getproglog)(GLuint,GLsizei,GLsizei*,GLchar*);

static struct {
    PFN_vap          VertexAttribPointer;
    PFN_vaip         VertexAttribIPointer;
    PFN_valp         VertexAttribLPointer;
    PFN_vad          VertexAttribDivisor;
    PFN_bindbuf      BindBuffer;
    PFN_getintv      GetIntegerv;
    PFN_getbufsub    GetBufferSubData;
    PFN_getbufparam  GetBufferParameteriv;
    PFN_getvaiv      GetVertexAttribiv;
    PFN_getvapv      GetVertexAttribPointerv;
    PFN_deia         DrawElementsInstancedBaseVertex;
    PFN_dai          DrawArraysInstanced;
    PFN_bindvao      BindVertexArray;
    PFN_gentex       GenTextures;
    PFN_acttex       ActiveTexture;
    PFN_bindtex      BindTexture;
    PFN_texbuf       TexBuffer;
    PFN_texbufrange  TexBufferRange;       /* may be NULL on 4.1 */
    PFN_bindbufbase  BindBufferBase;
    PFN_bindbufrange BindBufferRange;
    PFN_getuniloc    GetUniformLocation;
    PFN_getublkidx   GetUniformBlockIndex;
    PFN_ublkbind     UniformBlockBinding;
    PFN_uniform1i    Uniform1i;
    PFN_proguniform1i ProgramUniform1i;     /* present on 4.1; preferred */
    PFN_useprog      UseProgram;
    PFN_getprogiv    GetProgramiv;
    PFN_createshader CreateShader;
    PFN_deleteshader DeleteShader;
    PFN_shadersource ShaderSource;
    PFN_compileshader CompileShader;
    PFN_getshaderiv  GetShaderiv;
    PFN_getshaderlog GetShaderInfoLog;
    PFN_createprogram CreateProgram;
    PFN_deleteprogram DeleteProgram;
    PFN_attachshader AttachShader;
    PFN_detachshader DetachShader;
    PFN_linkprogram  LinkProgram;
    PFN_getproglog   GetProgramInfoLog;
    int loaded;
} R;

static void real_load(void)
{
    if (R.loaded) return;
    R.loaded = 1;
    R.VertexAttribPointer  = (PFN_vap)        gl_get_real("glVertexAttribPointer");
    R.VertexAttribIPointer = (PFN_vaip)       gl_get_real("glVertexAttribIPointer");
    R.VertexAttribLPointer = (PFN_valp)       gl_get_real("glVertexAttribLPointer");
    R.VertexAttribDivisor  = (PFN_vad)        gl_get_real("glVertexAttribDivisor");
    R.BindBuffer           = (PFN_bindbuf)    gl_get_real("glBindBuffer");
    R.GetIntegerv          = (PFN_getintv)    gl_get_real("glGetIntegerv");
    R.GetBufferSubData     = (PFN_getbufsub)  gl_get_real("glGetBufferSubData");
    R.GetBufferParameteriv = (PFN_getbufparam)gl_get_real("glGetBufferParameteriv");
    R.GetVertexAttribiv    = (PFN_getvaiv)    gl_get_real("glGetVertexAttribiv");
    R.GetVertexAttribPointerv = (PFN_getvapv) gl_get_real("glGetVertexAttribPointerv");
    R.DrawElementsInstancedBaseVertex = (PFN_deia) gl_get_real("glDrawElementsInstancedBaseVertex");
    R.DrawArraysInstanced  = (PFN_dai)        gl_get_real("glDrawArraysInstanced");
    R.BindVertexArray      = (PFN_bindvao)    gl_get_real("glBindVertexArray");
    R.GenTextures          = (PFN_gentex)     gl_get_real("glGenTextures");
    R.ActiveTexture        = (PFN_acttex)     gl_get_real("glActiveTexture");
    R.BindTexture          = (PFN_bindtex)    gl_get_real("glBindTexture");
    R.TexBuffer            = (PFN_texbuf)     gl_get_real("glTexBuffer");
    R.TexBufferRange       = (PFN_texbufrange)gl_get_real("glTexBufferRange"); /* NULL on 4.1 */
    R.BindBufferBase       = (PFN_bindbufbase)gl_get_real("glBindBufferBase");
    R.BindBufferRange      = (PFN_bindbufrange)gl_get_real("glBindBufferRange");
    R.GetUniformLocation   = (PFN_getuniloc)  gl_get_real("glGetUniformLocation");
    R.GetUniformBlockIndex = (PFN_getublkidx) gl_get_real("glGetUniformBlockIndex");
    R.UniformBlockBinding  = (PFN_ublkbind)   gl_get_real("glUniformBlockBinding");
    R.Uniform1i            = (PFN_uniform1i)   gl_get_real("glUniform1i");
    R.ProgramUniform1i     = (PFN_proguniform1i)gl_get_real("glProgramUniform1i");
    R.UseProgram           = (PFN_useprog)    gl_get_real("glUseProgram");
    R.GetProgramiv         = (PFN_getprogiv)  gl_get_real("glGetProgramiv");
    R.CreateShader         = (PFN_createshader)gl_get_real("glCreateShader");
    R.DeleteShader         = (PFN_deleteshader)gl_get_real("glDeleteShader");
    R.ShaderSource         = (PFN_shadersource)gl_get_real("glShaderSource");
    R.CompileShader        = (PFN_compileshader)gl_get_real("glCompileShader");
    R.GetShaderiv          = (PFN_getshaderiv) gl_get_real("glGetShaderiv");
    R.GetShaderInfoLog     = (PFN_getshaderlog)gl_get_real("glGetShaderInfoLog");
    R.CreateProgram        = (PFN_createprogram)gl_get_real("glCreateProgram");
    R.DeleteProgram        = (PFN_deleteprogram)gl_get_real("glDeleteProgram");
    R.AttachShader         = (PFN_attachshader)gl_get_real("glAttachShader");
    R.DetachShader         = (PFN_detachshader)gl_get_real("glDetachShader");
    R.LinkProgram          = (PFN_linkprogram) gl_get_real("glLinkProgram");
    R.GetProgramInfoLog    = (PFN_getproglog)  gl_get_real("glGetProgramInfoLog");
}

/* ============================================================================
 * 5. COMMON VAO LIFECYCLE + ATTRIB STATE WRAPPERS
 *
 *  These wrappers are shared by A and B: both the classic glVertexAttribPointer
 *  path (A) and the separate-format path (B) must keep one VaoState consistent.
 *  We forward to the real GL and update the shared table.
 * ========================================================================== */

static void w_glBindVertexArray(GLuint vao)
{
    real_load();
    if (R.BindVertexArray) R.BindVertexArray(vao);
    g_current_vao = vao;
    vao_insert(vao);
}

/* Component C: GL_SHADER_STORAGE_BUFFER is an invalid buffer target on 4.1.
 * The engine binds it and uploads through glBufferData/glBufferSubData/
 * glMapBufferRange with that target -- on 4.1 those all fail INVALID_ENUM and
 * the SSBO data is silently lost (observed: every SSBO buffer size==0 ->
 * invisible terrain/characters). Remap the target to GL_TEXTURE_BUFFER: a
 * valid, otherwise-unused binding point. Buffer objects are target-agnostic;
 * only the binding point differs, so uploads land in the same buffer the TBO
 * view reads. */
static GLenum c_remap_target(GLenum t)
{
    return (t == GL_SHADER_STORAGE_BUFFER) ? GL_TEXTURE_BUFFER : t;
}

static void w_glBindBuffer(GLenum target, GLuint buffer)
{
    real_load();
    if (R.BindBuffer) R.BindBuffer(c_remap_target(target), buffer);
    if (target == GL_ARRAY_BUFFER) g_array_buffer = buffer;
}

typedef void  (*PFN_bufdata)(GLenum,GLsizeiptr,const void*,GLenum);
typedef void  (*PFN_bufsub)(GLenum,GLintptr,GLsizeiptr,const void*);
typedef void *(*PFN_mapbufrange)(GLenum,GLintptr,GLsizeiptr,GLbitfield);
typedef void *(*PFN_mapbuf)(GLenum,GLenum);
typedef GLboolean (*PFN_unmapbuf)(GLenum);
typedef void  (*PFN_flushmapped)(GLenum,GLintptr,GLsizeiptr);
typedef void  (*PFN_copybufsub)(GLenum,GLenum,GLintptr,GLintptr,GLsizeiptr);

static void w_glBufferData(GLenum target, GLsizeiptr size, const void *data, GLenum usage)
{
    static PFN_bufdata p; if (!p) p = (PFN_bufdata)gl_get_real("glBufferData");
    if (p) p(c_remap_target(target), size, data, usage);
}
static void w_glBufferSubData(GLenum target, GLintptr off, GLsizeiptr size, const void *data)
{
    static PFN_bufsub p; if (!p) p = (PFN_bufsub)gl_get_real("glBufferSubData");
    if (p) p(c_remap_target(target), off, size, data);
}
static void *w_glMapBufferRange(GLenum target, GLintptr off, GLsizeiptr len, GLbitfield access)
{
    static PFN_mapbufrange p; if (!p) p = (PFN_mapbufrange)gl_get_real("glMapBufferRange");
    return p ? p(c_remap_target(target), off, len, access) : NULL;
}
static void *w_glMapBuffer(GLenum target, GLenum access)
{
    static PFN_mapbuf p; if (!p) p = (PFN_mapbuf)gl_get_real("glMapBuffer");
    return p ? p(c_remap_target(target), access) : NULL;
}
static GLboolean w_glUnmapBuffer(GLenum target)
{
    static PFN_unmapbuf p; if (!p) p = (PFN_unmapbuf)gl_get_real("glUnmapBuffer");
    return p ? p(c_remap_target(target)) : GL_FALSE;
}
static void w_glFlushMappedBufferRange(GLenum target, GLintptr off, GLsizeiptr len)
{
    static PFN_flushmapped p; if (!p) p = (PFN_flushmapped)gl_get_real("glFlushMappedBufferRange");
    if (p) p(c_remap_target(target), off, len);
}
static void w_glCopyBufferSubData(GLenum rt, GLenum wt, GLintptr ro, GLintptr wo, GLsizeiptr size)
{
    static PFN_copybufsub p; if (!p) p = (PFN_copybufsub)gl_get_real("glCopyBufferSubData");
    if (p) p(c_remap_target(rt), c_remap_target(wt), ro, wo, size);
}
static void w_glGetBufferSubData2(GLenum target, GLintptr off, GLsizeiptr size, void *data)
{
    static PFN_getbufsub p; if (!p) p = (PFN_getbufsub)gl_get_real("glGetBufferSubData");
    if (p) p(c_remap_target(target), off, size, data);
}
static void w_glGetBufferParameteriv2(GLenum target, GLenum pname, GLint *out)
{
    static PFN_getbufparam p; if (!p) p = (PFN_getbufparam)gl_get_real("glGetBufferParameteriv");
    if (p) p(c_remap_target(target), pname, out);
}

static void w_glGenVertexArrays(GLsizei n, GLuint *arrays)
{
    real_load();
    typedef void (*PFN)(GLsizei,GLuint*);
    static PFN real;
    if (!real) real = (PFN)gl_get_real("glGenVertexArrays");
    if (real) real(n, arrays);
    if (arrays) for (GLsizei i = 0; i < n; ++i) vao_insert(arrays[i]);
}

static void w_glDeleteVertexArrays(GLsizei n, const GLuint *arrays)
{
    real_load();
    typedef void (*PFN)(GLsizei,const GLuint*);
    static PFN real;
    if (!real) real = (PFN)gl_get_real("glDeleteVertexArrays");
    if (real) real(n, arrays);
    if (arrays) for (GLsizei i = 0; i < n; ++i) {
        VaoState *s = vao_lookup(arrays[i]);
        if (s) s->used = 0;     /* engine deletes VAOs rarely (level transitions) */
        if (arrays[i] == g_current_vao) g_current_vao = 0;
    }
}

/* recompute resolvedStride/offset for the classic path */
static void row_resolve_classic(AttribRow *a, GLuint buffer, GLsizei stride,
                                const void *ptr)
{
    a->resolvedBuffer     = buffer;
    a->resolvedBaseOffset = (GLintptr)(uintptr_t)ptr;
    a->resolvedStride     = (stride > 0) ? stride
                                         : (GLsizei)(a->size * gl_type_size(a->type));
    a->resolvedDivisor    = 0;     /* set later by glVertexAttribDivisor */
    a->resolvedValid      = 1;
}

static void w_glVertexAttribPointer(GLuint i, GLint size, GLenum type,
                                    GLboolean norm, GLsizei stride, const void *ptr)
{
    real_load();
    if (i < MAX_ATTRIBS) {
        AttribRow *a = &vao_current()->attr[i];
        a->hasFormat = GL_TRUE; a->fmtClass = FMT_FLOAT;
        a->size = size; a->type = type; a->normalized = norm;
        /* preserve any divisor already set */
        GLuint div = a->resolvedDivisor;
        row_resolve_classic(a, g_array_buffer, stride, ptr);
        a->resolvedDivisor = div;
    }
    if (R.VertexAttribPointer) R.VertexAttribPointer(i, size, type, norm, stride, ptr);
}

static void w_glVertexAttribIPointer(GLuint i, GLint size, GLenum type,
                                     GLsizei stride, const void *ptr)
{
    real_load();
    if (i < MAX_ATTRIBS) {
        AttribRow *a = &vao_current()->attr[i];
        a->hasFormat = GL_TRUE; a->fmtClass = FMT_INT;
        a->size = size; a->type = type; a->normalized = GL_FALSE;
        GLuint div = a->resolvedDivisor;
        row_resolve_classic(a, g_array_buffer, stride, ptr);
        a->resolvedDivisor = div;
    }
    if (R.VertexAttribIPointer) R.VertexAttribIPointer(i, size, type, stride, ptr);
}

static void w_glVertexAttribLPointer(GLuint i, GLint size, GLenum type,
                                     GLsizei stride, const void *ptr)
{
    real_load();
    if (i < MAX_ATTRIBS) {
        AttribRow *a = &vao_current()->attr[i];
        a->hasFormat = GL_TRUE; a->fmtClass = FMT_LONG;
        a->size = size; a->type = type; a->normalized = GL_FALSE;
        GLuint div = a->resolvedDivisor;
        row_resolve_classic(a, g_array_buffer, stride, ptr);
        a->resolvedDivisor = div;
    }
    if (R.VertexAttribLPointer) R.VertexAttribLPointer(i, size, type, stride, ptr);
}

static void w_glEnableVertexAttribArray(GLuint i)
{
    real_load();
    typedef void (*PFN)(GLuint); static PFN real;
    if (!real) real = (PFN)gl_get_real("glEnableVertexAttribArray");
    if (real) real(i);
    if (i < MAX_ATTRIBS) vao_current()->attr[i].enabled = GL_TRUE;
}
static void w_glDisableVertexAttribArray(GLuint i)
{
    real_load();
    typedef void (*PFN)(GLuint); static PFN real;
    if (!real) real = (PFN)gl_get_real("glDisableVertexAttribArray");
    if (real) real(i);
    if (i < MAX_ATTRIBS) vao_current()->attr[i].enabled = GL_FALSE;
}
static void w_glVertexAttribDivisor(GLuint i, GLuint d)
{
    real_load();
    if (R.VertexAttribDivisor) R.VertexAttribDivisor(i, d);
    if (i < MAX_ATTRIBS) vao_current()->attr[i].resolvedDivisor = d;
}

/* ============================================================================
 * COMPONENT B : vertex_attrib_binding (separate-format -> combined 4.1 model)
 *
 *  The engine declares format once (glVertexAttribFormat/IFormat/LFormat +
 *  glVertexAttribBinding) and binds buffers to slots (glBindVertexBuffer +
 *  glVertexBindingDivisor). GL 4.1 has none of these. We shadow format+binding
 *  per VAO and EAGERLY FUSE them into glVertexAttribPointer/IPointer/LPointer +
 *  glVertexAttribDivisor whenever both halves are known. The fuse writes the
 *  same AttribRow that A consumes.
 * ========================================================================== */

static void b_fuse_one(VaoState *vao, GLuint idx)
{
    if (!vao || idx >= MAX_ATTRIBS) return;
    AttribRow *a = &vao->attr[idx];
    if (!a->hasFormat) return;
    if (a->bindingIndex >= MAX_BINDINGS) return;
    BindingRow *b = &vao->bind[a->bindingIndex];
    if (!b->hasBuffer) return;

    real_load();

    /* glVertexAttribPointer captures whatever is bound to GL_ARRAY_BUFFER.
     * Save the engine's current binding, point at the slot buffer, restore. */
    GLint prev = 0;
    if (R.GetIntegerv) R.GetIntegerv(GL_ARRAY_BUFFER_BINDING, &prev);
    if (R.BindBuffer) R.BindBuffer(GL_ARRAY_BUFFER, b->buffer);

    const void *ptr = (const void *)(b->offset + (GLintptr)a->relativeOffset);
    switch (a->fmtClass) {
        case FMT_LONG: if (R.VertexAttribLPointer) R.VertexAttribLPointer(idx, a->size, a->type, b->stride, ptr); break;
        case FMT_INT:  if (R.VertexAttribIPointer) R.VertexAttribIPointer(idx, a->size, a->type, b->stride, ptr); break;
        default:       if (R.VertexAttribPointer)  R.VertexAttribPointer(idx, a->size, a->type, a->normalized, b->stride, ptr); break;
    }
    if (R.VertexAttribDivisor) R.VertexAttribDivisor(idx, b->divisor);

    if (R.BindBuffer) R.BindBuffer(GL_ARRAY_BUFFER, (GLuint)prev);

    /* publish resolved state for Component A */
    a->resolvedBuffer     = b->buffer;
    a->resolvedBaseOffset = b->offset + (GLintptr)a->relativeOffset;
    a->resolvedStride     = (b->stride > 0) ? b->stride
                                            : (GLsizei)(a->size * gl_type_size(a->type));
    a->resolvedDivisor    = b->divisor;
    a->resolvedValid      = 1;
}

static void b_fuse_slot(VaoState *vao, GLuint slot)
{
    for (GLuint i = 0; i < MAX_ATTRIBS; ++i)
        if (vao->attr[i].hasFormat && vao->attr[i].bindingIndex == slot)
            b_fuse_one(vao, i);
}

static void b_set_format(GLuint idx, GLint size, GLenum type, GLboolean norm,
                         GLuint relOff, FmtClass cls)
{
    if (idx >= MAX_ATTRIBS) return;
    VaoState *vao = vao_current();
    AttribRow *a = &vao->attr[idx];
    a->hasFormat = GL_TRUE; a->fmtClass = cls;
    a->size = size; a->type = type; a->normalized = norm; a->relativeOffset = relOff;
    b_fuse_one(vao, idx);
}

static void w_glVertexAttribFormat(GLuint i, GLint sz, GLenum t, GLboolean n, GLuint ro)
{ b_set_format(i, sz, t, n, ro, FMT_FLOAT); }
static void w_glVertexAttribIFormat(GLuint i, GLint sz, GLenum t, GLuint ro)
{ b_set_format(i, sz, t, GL_FALSE, ro, FMT_INT); }
static void w_glVertexAttribLFormat(GLuint i, GLint sz, GLenum t, GLuint ro)
{ b_set_format(i, sz, t, GL_FALSE, ro, FMT_LONG); }

static void w_glVertexAttribBinding(GLuint idx, GLuint binding)
{
    if (idx >= MAX_ATTRIBS || binding >= MAX_BINDINGS) return;
    VaoState *vao = vao_current();
    vao->attr[idx].bindingIndex = binding;
    b_fuse_one(vao, idx);
}

static void w_glBindVertexBuffer(GLuint slot, GLuint buffer, GLintptr offset, GLsizei stride)
{
    if (slot >= MAX_BINDINGS) return;
    VaoState *vao = vao_current();
    BindingRow *b = &vao->bind[slot];
    b->buffer = buffer; b->offset = offset; b->stride = stride; b->hasBuffer = GL_TRUE;
    b_fuse_slot(vao, slot);
}

static void w_glBindVertexBuffers(GLuint first, GLsizei count, const GLuint *buffers,
                                  const GLintptr *offsets, const GLsizei *strides)
{
    VaoState *vao = vao_current();
    for (GLsizei i = 0; i < count; ++i) {
        GLuint slot = first + (GLuint)i;
        if (slot >= MAX_BINDINGS) break;
        BindingRow *b = &vao->bind[slot];
        if (buffers && offsets && strides) {
            b->buffer = buffers[i]; b->offset = offsets[i]; b->stride = strides[i];
        } else { /* NULL arrays = unbind range */
            b->buffer = 0; b->offset = 0; b->stride = 0;
        }
        b->hasBuffer = GL_TRUE;
        b_fuse_slot(vao, slot);
    }
}

static void w_glVertexBindingDivisor(GLuint slot, GLuint divisor)
{
    if (slot >= MAX_BINDINGS) return;
    VaoState *vao = vao_current();
    vao->bind[slot].divisor = divisor;
    b_fuse_slot(vao, slot);
}

static void w_glVertexArrayBindingDivisor(GLuint vaoName, GLuint slot, GLuint divisor)
{
    if (slot >= MAX_BINDINGS) return;
    real_load();
    VaoState *vao = vao_lookup(vaoName); if (!vao) vao = vao_insert(vaoName);
    if (!vao) return;
    vao->bind[slot].divisor = divisor;
    /* DSA: must operate while the named VAO is bound */
    GLint prevVao = 0;
    if (R.GetIntegerv) R.GetIntegerv(GL_VERTEX_ARRAY_BINDING, &prevVao);
    if (R.BindVertexArray) R.BindVertexArray(vaoName);
    GLuint save_cur = g_current_vao; g_current_vao = vaoName;
    b_fuse_slot(vao, slot);
    if (R.BindVertexArray) R.BindVertexArray((GLuint)prevVao);
    g_current_vao = save_cur;
}

/* ============================================================================
 * COMPONENT A : base_instance + multi_draw_indirect emulation
 *
 *  nv_draw_id (location 7, instanced divisor=1) is fed per sub-draw via each
 *  command's baseInstance. macOS 4.1 lacks base_instance, so we slide the base
 *  pointer of every enabled, divisor>0 attribute forward by
 *  baseInstance*resolvedStride and issue a plain instanced draw. With
 *  instanceCount=1 & divisor=1 the fetched element == baseInstance, exactly as
 *  ARB_base_instance would have produced. Shader-agnostic: NO glShaderSource
 *  rewrite is needed for base_instance.
 * ========================================================================== */

typedef struct { GLuint count, instanceCount, firstIndex; GLint baseVertex; GLuint baseInstance; } ElemCmd;
typedef struct { GLuint count, instanceCount, first, baseInstance; } ArrCmd;

/* Slide / restore one attribute. We re-point with the SLOT/CLASSIC type
 * dispatch derived from the resolved row, binding its own buffer first. */
static void a_point_attr(GLuint idx, const AttribRow *a, GLintptr extra_bytes)
{
    const void *p = (const void *)(a->resolvedBaseOffset + extra_bytes);
    if (R.BindBuffer) R.BindBuffer(GL_ARRAY_BUFFER, a->resolvedBuffer);
    switch (a->fmtClass) {
        case FMT_LONG: if (R.VertexAttribLPointer) R.VertexAttribLPointer(idx, a->size, a->type, a->resolvedStride, p); break;
        case FMT_INT:  if (R.VertexAttribIPointer) R.VertexAttribIPointer(idx, a->size, a->type, a->resolvedStride, p); break;
        default:       if (R.VertexAttribPointer)  R.VertexAttribPointer(idx, a->size, a->type, a->normalized, a->resolvedStride, p); break;
    }
}

/* Fetch drawcount commands honoring stride. If a buffer is bound to
 * GL_DRAW_INDIRECT_BUFFER, `indirect` is a byte offset into it; pull bytes with
 * glGetBufferSubData (works for persistent/coherent mapped buffers). Otherwise
 * `indirect` is a client pointer. Caller frees. */
static void *a_fetch_cmds(const void *indirect, GLsizei drawcount, GLsizei stride, size_t unit)
{
    if (drawcount <= 0) return NULL;
    GLint ibuf = 0;
    if (R.GetIntegerv) R.GetIntegerv(GL_DRAW_INDIRECT_BUFFER_BINDING, &ibuf);
    GLsizei eff = stride ? stride : (GLsizei)unit;
    void *out = malloc(unit * (size_t)drawcount);
    if (!out) return NULL;
    if (ibuf != 0 && R.GetBufferSubData) {
        GLintptr base = (GLintptr)(uintptr_t)indirect;
        char *dst = (char *)out;
        for (GLsizei i = 0; i < drawcount; ++i)
            R.GetBufferSubData(GL_DRAW_INDIRECT_BUFFER, base + (GLintptr)i * eff,
                               (GLsizeiptr)unit, dst + (size_t)i * unit);
    } else {
        const char *src = (const char *)indirect; char *dst = (char *)out;
        for (GLsizei i = 0; i < drawcount; ++i)
            memcpy(dst + (size_t)i * unit, src + (size_t)i * eff, unit);
    }
    return out;
}

/* gather indices of enabled, divisor>0 attributes; resolve from live GL if a
 * row was never recorded by A or B (defensive fallback). Returns count. */
static int a_gather_instanced(VaoState *v, GLuint *idx_out)
{
    int n = 0;
    for (GLuint i = 0; i < MAX_ATTRIBS; ++i) {
        AttribRow *a = &v->attr[i];
        if (!a->resolvedValid && R.GetVertexAttribiv) {
            GLint e = 0, d = 0;
            R.GetVertexAttribiv(i, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &e);
            R.GetVertexAttribiv(i, GL_VERTEX_ATTRIB_ARRAY_DIVISOR, &d);
            if (e && d) {
                GLint sz=0,ty=0,st=0,nm=0,ii=0,bb=0; void *pp=0;
                R.GetVertexAttribiv(i, GL_VERTEX_ATTRIB_ARRAY_SIZE,&sz);
                R.GetVertexAttribiv(i, GL_VERTEX_ATTRIB_ARRAY_TYPE,&ty);
                R.GetVertexAttribiv(i, GL_VERTEX_ATTRIB_ARRAY_STRIDE,&st);
                R.GetVertexAttribiv(i, GL_VERTEX_ATTRIB_ARRAY_NORMALIZED,&nm);
                R.GetVertexAttribiv(i, GL_VERTEX_ATTRIB_ARRAY_INTEGER,&ii);
                R.GetVertexAttribiv(i, GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING,&bb);
                if (R.GetVertexAttribPointerv) R.GetVertexAttribPointerv(i, GL_VERTEX_ATTRIB_ARRAY_POINTER, &pp);
                a->enabled = (GLboolean)e; a->resolvedDivisor = (GLuint)d;
                a->size = sz; a->type = (GLenum)ty; a->normalized = (GLboolean)nm;
                a->fmtClass = ii ? FMT_INT : FMT_FLOAT;
                a->resolvedBuffer = (GLuint)bb;
                a->resolvedBaseOffset = (GLintptr)(uintptr_t)pp;
                a->resolvedStride = (st > 0) ? st : (GLsizei)(sz * gl_type_size((GLenum)ty));
                a->hasFormat = GL_TRUE; a->resolvedValid = GL_TRUE;
            }
        }
        if (a->enabled && a->resolvedValid && a->resolvedDivisor > 0)
            idx_out[n++] = i;
    }
    return n;
}

static void a_emulate_elements(GLenum mode, GLenum type, const void *indirect,
                               GLsizei drawcount, GLsizei stride)
{
    real_load();
    if (drawcount <= 0 || !R.DrawElementsInstancedBaseVertex) return;
    ElemCmd *cmds = (ElemCmd *)a_fetch_cmds(indirect, drawcount, stride, sizeof(ElemCmd));
    if (!cmds) return;

    VaoState *v = vao_current();
    GLuint inst[MAX_ATTRIBS];
    int ninst = a_gather_instanced(v, inst);

    GLsizei idxSize = (type == GL_UNSIGNED_BYTE) ? 1 :
                      (type == GL_UNSIGNED_SHORT) ? 2 : 4;
    GLint savedAB = 0; if (R.GetIntegerv) R.GetIntegerv(GL_ARRAY_BUFFER_BINDING, &savedAB);
    int slid = 0;

    for (GLsizei c = 0; c < drawcount; ++c) {
        ElemCmd cmd = cmds[c];
        if (cmd.count == 0 || cmd.instanceCount == 0) continue;
        const void *idxOff = (const void *)((uintptr_t)cmd.firstIndex * (uintptr_t)idxSize);

        if (cmd.baseInstance != 0 && ninst > 0) {
            for (int k = 0; k < ninst; ++k) {
                AttribRow *a = &v->attr[inst[k]];
                a_point_attr(inst[k], a, (GLintptr)cmd.baseInstance * (GLintptr)a->resolvedStride);
            }
            slid = 1;
        } else if (slid) {
            for (int k = 0; k < ninst; ++k) a_point_attr(inst[k], &v->attr[inst[k]], 0);
            slid = 0;
        }
        R.DrawElementsInstancedBaseVertex(mode, (GLsizei)cmd.count, type, idxOff,
                                          (GLsizei)cmd.instanceCount, cmd.baseVertex);
    }
    if (slid) for (int k = 0; k < ninst; ++k) a_point_attr(inst[k], &v->attr[inst[k]], 0);
    if (R.BindBuffer) R.BindBuffer(GL_ARRAY_BUFFER, (GLuint)savedAB);
    g_array_buffer = (GLuint)savedAB;
    free(cmds);
}

static void a_emulate_arrays(GLenum mode, const void *indirect,
                             GLsizei drawcount, GLsizei stride)
{
    real_load();
    if (drawcount <= 0 || !R.DrawArraysInstanced) return;
    ArrCmd *cmds = (ArrCmd *)a_fetch_cmds(indirect, drawcount, stride, sizeof(ArrCmd));
    if (!cmds) return;

    VaoState *v = vao_current();
    GLuint inst[MAX_ATTRIBS];
    int ninst = a_gather_instanced(v, inst);
    GLint savedAB = 0; if (R.GetIntegerv) R.GetIntegerv(GL_ARRAY_BUFFER_BINDING, &savedAB);
    int slid = 0;

    for (GLsizei c = 0; c < drawcount; ++c) {
        ArrCmd cmd = cmds[c];
        if (cmd.count == 0 || cmd.instanceCount == 0) continue;
        if (cmd.baseInstance != 0 && ninst > 0) {
            for (int k = 0; k < ninst; ++k) {
                AttribRow *a = &v->attr[inst[k]];
                a_point_attr(inst[k], a, (GLintptr)cmd.baseInstance * (GLintptr)a->resolvedStride);
            }
            slid = 1;
        } else if (slid) {
            for (int k = 0; k < ninst; ++k) a_point_attr(inst[k], &v->attr[inst[k]], 0);
            slid = 0;
        }
        R.DrawArraysInstanced(mode, (GLint)cmd.first, (GLsizei)cmd.count, (GLsizei)cmd.instanceCount);
    }
    if (slid) for (int k = 0; k < ninst; ++k) a_point_attr(inst[k], &v->attr[inst[k]], 0);
    if (R.BindBuffer) R.BindBuffer(GL_ARRAY_BUFFER, (GLuint)savedAB);
    g_array_buffer = (GLuint)savedAB;
    free(cmds);
}

/* public draw wrappers returned by gl_get_proc */
static void w_glMultiDrawElementsIndirect(GLenum mode, GLenum type, const void *indirect,
                                          GLsizei drawcount, GLsizei stride)
{ a_emulate_elements(mode, type, indirect, drawcount, stride); }

static void w_glMultiDrawArraysIndirect(GLenum mode, const void *indirect,
                                        GLsizei drawcount, GLsizei stride)
{ a_emulate_arrays(mode, indirect, drawcount, stride); }

/* single-command indirect: 4.0/native but baseInstance is ignored by 4.1 ->
 * route through emulation as a 1-command multidraw. */
static void w_glDrawElementsIndirect(GLenum mode, GLenum type, const void *indirect)
{ a_emulate_elements(mode, type, indirect, 1, 0); }
static void w_glDrawArraysIndirect(GLenum mode, const void *indirect)
{ a_emulate_arrays(mode, indirect, 1, 0); }

/* direct base-instance draws (ABSENT on 4.1) */
static void w_glDrawElementsInstancedBaseInstance(GLenum mode, GLsizei count, GLenum type,
        const void *indices, GLsizei instanceCount, GLuint baseInstance)
{
    real_load();
    if (!R.DrawElementsInstancedBaseVertex) return;
    VaoState *v = vao_current();
    GLuint inst[MAX_ATTRIBS]; int ninst = a_gather_instanced(v, inst);
    GLint savedAB = 0; if (R.GetIntegerv) R.GetIntegerv(GL_ARRAY_BUFFER_BINDING, &savedAB);
    if (baseInstance != 0)
        for (int k = 0; k < ninst; ++k) {
            AttribRow *a = &v->attr[inst[k]];
            a_point_attr(inst[k], a, (GLintptr)baseInstance * (GLintptr)a->resolvedStride);
        }
    R.DrawElementsInstancedBaseVertex(mode, count, type, indices, instanceCount, 0);
    if (baseInstance != 0)
        for (int k = 0; k < ninst; ++k) a_point_attr(inst[k], &v->attr[inst[k]], 0);
    if (R.BindBuffer) R.BindBuffer(GL_ARRAY_BUFFER, (GLuint)savedAB);
    g_array_buffer = (GLuint)savedAB;
}

static void w_glDrawElementsInstancedBaseVertexBaseInstance(GLenum mode, GLsizei count,
        GLenum type, const void *indices, GLsizei instanceCount, GLint baseVertex, GLuint baseInstance)
{
    real_load();
    if (!R.DrawElementsInstancedBaseVertex) return;
    VaoState *v = vao_current();
    GLuint inst[MAX_ATTRIBS]; int ninst = a_gather_instanced(v, inst);
    GLint savedAB = 0; if (R.GetIntegerv) R.GetIntegerv(GL_ARRAY_BUFFER_BINDING, &savedAB);
    if (baseInstance != 0)
        for (int k = 0; k < ninst; ++k) {
            AttribRow *a = &v->attr[inst[k]];
            a_point_attr(inst[k], a, (GLintptr)baseInstance * (GLintptr)a->resolvedStride);
        }
    R.DrawElementsInstancedBaseVertex(mode, count, type, indices, instanceCount, baseVertex);
    if (baseInstance != 0)
        for (int k = 0; k < ninst; ++k) a_point_attr(inst[k], &v->attr[inst[k]], 0);
    if (R.BindBuffer) R.BindBuffer(GL_ARRAY_BUFFER, (GLuint)savedAB);
    g_array_buffer = (GLuint)savedAB;
}

static void w_glDrawArraysInstancedBaseInstance(GLenum mode, GLint first, GLsizei count,
        GLsizei instanceCount, GLuint baseInstance)
{
    real_load();
    if (!R.DrawArraysInstanced) return;
    VaoState *v = vao_current();
    GLuint inst[MAX_ATTRIBS]; int ninst = a_gather_instanced(v, inst);
    GLint savedAB = 0; if (R.GetIntegerv) R.GetIntegerv(GL_ARRAY_BUFFER_BINDING, &savedAB);
    if (baseInstance != 0)
        for (int k = 0; k < ninst; ++k) {
            AttribRow *a = &v->attr[inst[k]];
            a_point_attr(inst[k], a, (GLintptr)baseInstance * (GLintptr)a->resolvedStride);
        }
    R.DrawArraysInstanced(mode, first, count, instanceCount);
    if (baseInstance != 0)
        for (int k = 0; k < ninst; ++k) a_point_attr(inst[k], &v->attr[inst[k]], 0);
    if (R.BindBuffer) R.BindBuffer(GL_ARRAY_BUFFER, (GLuint)savedAB);
    g_array_buffer = (GLuint)savedAB;
}

/* ============================================================================
 * COMPONENT C : SSBO -> Texture Buffer Object  (runtime view side)
 *
 *  SSBOs reach GL only via glBindBufferBase/Range(GL_SHADER_STORAGE_BUFFER,...).
 *  We swallow those, lazily create one persistent TBO texture per binding slot,
 *  point it at the engine's live buffer with glTexBuffer(GL_RGBA32F), and bind
 *  it to a reserved high texture unit. The rewritten GLSL reads it via
 *  texelFetch (see C rewrite + accessors below). glTexBufferRange is ABSENT on
 *  this driver, so non-zero range offsets use the texel-base fallback uniform.
 * ========================================================================== */

#define SSBO_MAX_BINDINGS 8
static GLuint  c_tbo_tex[SSBO_MAX_BINDINGS];
static int     c_unit_base = 24;     /* reserved units; recomputed at init */
static int     c_inited;

static void c_init_once(void)
{
    if (c_inited) return;
    c_inited = 1;
    real_load();
    /* Place reserved SSBO TBO units just below the combined-units ceiling, clear
     * of game sampler units 1..15. Default 24; clamp to a safe dynamic value. */
    if (R.GetIntegerv) {
        GLint comb = 0;
        R.GetIntegerv(GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS, &comb);
        if (comb >= (int)(24 + SSBO_MAX_BINDINGS)) c_unit_base = 24;
        else if (comb >= (int)(16 + SSBO_MAX_BINDINGS)) c_unit_base = comb - SSBO_MAX_BINDINGS;
        else c_unit_base = 16;  /* extreme fallback; game samplers end at 15 */
        shim_log("[C] MAX_COMBINED_TEXTURE_IMAGE_UNITS=%d, SSBO_UNIT_BASE=%d", comb, c_unit_base);
    }
}

static GLuint c_tex_for(GLuint binding)
{
    if (binding >= SSBO_MAX_BINDINGS) return 0;
    if (c_tbo_tex[binding] == 0 && R.GenTextures) R.GenTextures(1, &c_tbo_tex[binding]);
    return c_tbo_tex[binding];
}

/* Point the reserved TBO for `binding` at buffer `buf`. Snapshot/restore the
 * active texture unit so engine state is untouched. */
static void c_point(GLuint binding, GLuint buf)
{
    if (binding >= SSBO_MAX_BINDINGS) return;
    c_init_once();
    GLuint tex = c_tex_for(binding);
    if (!tex || !R.ActiveTexture || !R.BindTexture || !R.TexBuffer) return;
    GLint saved = GL_TEXTURE0;
    if (R.GetIntegerv) R.GetIntegerv(GL_ACTIVE_TEXTURE, &saved);
    R.ActiveTexture(GL_TEXTURE0 + c_unit_base + binding);
    R.BindTexture(GL_TEXTURE_BUFFER, tex);
    R.TexBuffer(GL_TEXTURE_BUFFER, GL_RGBA32F, buf);   /* whole-buffer view */
    R.ActiveTexture((GLenum)saved);

    /* diagnostic: rate-limited SSBO bind traffic (slot, buffer id, size).
     * NOTE: GL_TEXTURE_BUFFER is now the redirected home of the engine's SSBO
     * binds, so we must save/restore the current binding, not zero it. */
    {
        static unsigned long n[SSBO_MAX_BINDINGS];
        unsigned long k = (binding < SSBO_MAX_BINDINGS) ? ++n[binding] : 0;
        if (k <= 4 || (k % 1000) == 0) {
            GLint sz = -1, savedbuf = 0;
            if (R.BindBuffer && R.GetBufferParameteriv && R.GetIntegerv) {
                R.GetIntegerv(GL_TEXTURE_BUFFER /*==TEXTURE_BUFFER_BINDING*/, &savedbuf);
                R.BindBuffer(GL_TEXTURE_BUFFER, buf);
                R.GetBufferParameteriv(GL_TEXTURE_BUFFER, 0x8764 /*GL_BUFFER_SIZE*/, &sz);
                R.BindBuffer(GL_TEXTURE_BUFFER, (GLuint)savedbuf);
            }
            shim_log("[C-BIND] slot=%u buf=%u size=%d (bind #%lu)", binding, buf, sz, k);
        }
    }
}

static void w_glBindBufferBase(GLenum target, GLuint index, GLuint buffer)
{
    real_load();
    if (target == GL_SHADER_STORAGE_BUFFER) { c_point(index, buffer); return; }
    if (R.BindBufferBase) R.BindBufferBase(target, index, buffer);   /* UBO etc. passthrough */
}

static void w_glBindBufferRange(GLenum target, GLuint index, GLuint buffer,
                                GLintptr offset, GLsizeiptr size)
{
    real_load();
    if (target == GL_SHADER_STORAGE_BUFFER) {
        c_point(index, buffer);
        /* TODO(live): if the engine ever passes offset!=0 for an SSBO, set the
         * per-block texel-base uniform via c_set_texel_base(prog, index,
         * offset/16) for the currently-bound program. offset is 256-aligned and
         * 256%16==0, so texel granularity is exact for every element stride.
         * Disasm suggests SSBO binds always use offset 0 (glBindBufferBase). */
        if (offset != 0) shim_log("[C] WARN SSBO BindBufferRange offset=%ld (texel-base fallback path)", (long)offset);
        return;
    }
    if (R.BindBufferRange) R.BindBufferRange(target, index, buffer, offset, size);
}

/* ---- per-program SSBO sampler registry (populated by the C rewriter) ------ */
typedef struct {
    GLuint program;
    int    count;
    char   block[SSBO_MAX_BINDINGS][32];
    GLuint binding[SSBO_MAX_BINDINGS];
} CProgRec;
#define C_MAX_PROGS 256
static CProgRec c_progs[C_MAX_PROGS];
static int c_prog_count;

/* register a samplerBuffer block for `program` (called from D's post-link pass
 * after transferring per-shader block records). */
static void c_register_block(GLuint program, const char *block, GLuint binding)
{
    CProgRec *r = NULL;
    for (int i = 0; i < c_prog_count; ++i)
        if (c_progs[i].program == program) { r = &c_progs[i]; break; }
    if (!r && c_prog_count < C_MAX_PROGS) { r = &c_progs[c_prog_count++]; r->program = program; r->count = 0; }
    if (r) {
        for (int j = 0; j < r->count; ++j)
            if (r->binding[j] == binding && !strcmp(r->block[j], block)) return; /* dedup */
        if (r->count < SSBO_MAX_BINDINGS) {
            strncpy(r->block[r->count], block, 31); r->block[r->count][31] = 0;
            r->binding[r->count] = binding; r->count++;
        }
    }
}

/* After link: set each samplerBuffer uniform to its reserved unit (via
 * glProgramUniform1i -- present, no glUseProgram needed) and texel-base to 0. */
static void c_postlink(GLuint program)
{
    real_load();
    c_init_once();
    char name[64];
    for (int i = 0; i < c_prog_count; ++i) {
        if (c_progs[i].program != program) continue;
        for (int j = 0; j < c_progs[i].count; ++j) {
            GLuint b = c_progs[i].binding[j];
            snprintf(name, sizeof name, "ssbo_%s", c_progs[i].block[j]);
            GLint loc = R.GetUniformLocation ? R.GetUniformLocation(program, name) : -1;
            if (loc >= 0 && R.ProgramUniform1i)
                R.ProgramUniform1i(program, loc, (GLint)(c_unit_base + b));
            snprintf(name, sizeof name, "ssbo_%s_texelbase", c_progs[i].block[j]);
            loc = R.GetUniformLocation ? R.GetUniformLocation(program, name) : -1;
            if (loc >= 0 && R.ProgramUniform1i)
                R.ProgramUniform1i(program, loc, 0);
        }
        return;
    }
}

/* ============================================================================
 * COMPONENT C + D : glShaderSource TEXT REWRITE PIPELINE
 *
 *  All transforms operate on the single concatenated source string. Order:
 *    1. version 430 -> 410 core              (D)
 *    2. strip #extension GL_KHR_vulkan_glsl   (D/shared)
 *    3. SSBO 'buffer' blocks -> TBO accessors (C)  [+ records blocks for shader]
 *    4. strip layout(binding=N) + capture     (D)  runs LAST
 * ========================================================================== */

/* ---- D step 1: #version 430[ core] -> 410 (in place; same length) ---------
 * Note: a bare "#version 410" defaults to the core profile on desktop GLSL
 * (>=150), which matches Apple's 4.1 core context. We do not need to append
 * " core"; doing so in place would change length and shift the buffer. */
static void rw_version(char *src)
{
    char *v = strstr(src, "#version");
    if (!v) return;
    char *p = v + 8;
    while (*p == ' ' || *p == '\t') ++p;
    if (p[0] == '4' && p[1] == '3' && p[2] == '0') { p[1] = '1'; p[2] = '0'; } /* 430->410 */
}

/* ---- D step 2: delete any line containing GL_KHR_vulkan_glsl --------------- */
static void rw_strip_khr(char *src)
{
    char *n;
    while ((n = strstr(src, "GL_KHR_vulkan_glsl")) != NULL) {
        char *ls = n; while (ls > src && ls[-1] != '\n') --ls;
        char *le = n; while (*le && *le != '\n') ++le;
        if (*le == '\n') ++le;
        memmove(ls, le, strlen(le) + 1);
    }
}

/* ---- C step 3 helpers: per-block accessor templates -----------------------
 * We splice an accessor block in place of the removed 'buffer' block, emit a
 * `layout(binding=K) uniform samplerBuffer ssbo_<name>;` so D's step 4 captures
 * + strips it (single binding protocol), then literally rewrite the
 * indexed-field reads. Field reads use texel base + per-element stride;
 * ssbo_<name>_texelbase (default 0) is added so a future glBindBufferRange
 * offset can be expressed in texels (256%16==0 => exact for every stride). */
static char *c_block_template(const char *blk, GLuint binding)
{
    char *buf = (char *)malloc(4096);
    if (!buf) return NULL;
    buf[0] = 0;

    char hdr[512];
    snprintf(hdr, sizeof hdr,
        "layout(binding = %u) uniform samplerBuffer ssbo_%s;\n"
        "uniform int ssbo_%s_texelbase;\n",
        binding, blk, blk);
    strcat(buf, hdr);

    if (!strcmp(blk, "shader_data_block")) {
        strcat(buf,
        "#define SD_T 7\n"
        "mat4 sd_model(int i){int o=ssbo_shader_data_block_texelbase+i*SD_T;return mat4("
            "texelFetch(ssbo_shader_data_block,o+0),texelFetch(ssbo_shader_data_block,o+1),"
            "texelFetch(ssbo_shader_data_block,o+2),texelFetch(ssbo_shader_data_block,o+3));}\n"
        "vec4 sd_color(int i){return texelFetch(ssbo_shader_data_block,ssbo_shader_data_block_texelbase+i*SD_T+4);}\n"
        "ivec4 sd_boffset(int i){return floatBitsToInt(texelFetch(ssbo_shader_data_block,ssbo_shader_data_block_texelbase+i*SD_T+5));}\n"
        "vec4 sd_ecolor(int i){return texelFetch(ssbo_shader_data_block,ssbo_shader_data_block_texelbase+i*SD_T+6);}\n");
    } else if (!strcmp(blk, "bones_layout")) {
        strcat(buf,
        "mat4 bones_data_get(int i){int o=ssbo_bones_layout_texelbase+i*4;return mat4("
            "texelFetch(ssbo_bones_layout,o+0),texelFetch(ssbo_bones_layout,o+1),"
            "texelFetch(ssbo_bones_layout,o+2),texelFetch(ssbo_bones_layout,o+3));}\n");
    } else if (!strcmp(blk, "decal_data_block")) {
        strcat(buf,
        "mat4 dd_model_tc(int i){int o=ssbo_decal_data_block_texelbase+i*4;return mat4("
            "texelFetch(ssbo_decal_data_block,o+0),texelFetch(ssbo_decal_data_block,o+1),"
            "texelFetch(ssbo_decal_data_block,o+2),texelFetch(ssbo_decal_data_block,o+3));}\n");
    } else if (!strcmp(blk, "terrain_data_block")) {
        strcat(buf,
        "vec4 td_quat(int i){return texelFetch(ssbo_terrain_data_block,ssbo_terrain_data_block_texelbase+i*2+0);}\n"
        "vec4 td_pos(int i){return texelFetch(ssbo_terrain_data_block,ssbo_terrain_data_block_texelbase+i*2+1);}\n");
    } else if (!strcmp(blk, "data_block")) {
        strcat(buf,
        "vec4 cd_color(int i){return texelFetch(ssbo_data_block,ssbo_data_block_texelbase+i*5+0);}\n"
        "mat4 cd_transform(int i){int o=ssbo_data_block_texelbase+i*5;return mat4("
            "texelFetch(ssbo_data_block,o+1),texelFetch(ssbo_data_block,o+2),"
            "texelFetch(ssbo_data_block,o+3),texelFetch(ssbo_data_block,o+4));}\n");
    } else {
        shim_log("[C] WARN unknown SSBO block '%s' -- no accessor template", blk);
    }
    return buf;
}

/* known block names + their engine binding, in match order */
typedef struct { const char *name; GLuint binding; } CBlockDef;
static const CBlockDef C_BLOCKS[] = {
    { "shader_data_block",  0 },
    { "bones_layout",       6 },
    { "decal_data_block",   0 },
    { "terrain_data_block", 0 },
    { "data_block",         1 },   /* compositor_2d */
};
#define C_NBLOCKS (int)(sizeof(C_BLOCKS)/sizeof(C_BLOCKS[0]))

/* field rewrite rules: arr[<idx>].field -> fn(int(<idx>)). */
typedef struct { const char *arr; const char *field; const char *fn; } CFieldRule;
static const CFieldRule C_FIELDS[] = {
    { "sdata",  ".boffset",   "sd_boffset" },
    { "sdata",  ".model",     "sd_model"   },
    { "sdata",  ".color",     "sd_color"   },
    { "sdata",  ".ecolor",    "sd_ecolor"  },
    { "bones_data", "",       "bones_data_get" }, /* whole-element mat4 access */
    { "decals", ".model_tc",  "dd_model_tc" },
    { "tdata",  ".quat",      "td_quat"    },
    { "tdata",  ".pos",       "td_pos"     },
    { "data",   ".transform", "cd_transform" },
    { "data",   ".color",     "cd_color"   },
};
#define C_NFIELDS (int)(sizeof(C_FIELDS)/sizeof(C_FIELDS[0]))

/* per-shader record of which SSBO blocks the rewriter emitted (transferred to
 * the program at link time so c_postlink can bind the samplerBuffer units). */
typedef struct { GLuint shader; int n; char blk[SSBO_MAX_BINDINGS][32]; GLuint bind[SSBO_MAX_BINDINGS]; } CShaderBlocks;
#define C_MAX_SHADERS 512
static CShaderBlocks c_shader_blocks[C_MAX_SHADERS];
static int c_shader_block_count;

static CShaderBlocks *c_sb_get(GLuint shader)
{
    for (int i = 0; i < c_shader_block_count; ++i)
        if (c_shader_blocks[i].shader == shader) return &c_shader_blocks[i];
    if (c_shader_block_count < C_MAX_SHADERS) {
        CShaderBlocks *s = &c_shader_blocks[c_shader_block_count++];
        memset(s, 0, sizeof(*s)); s->shader = shader; return s;
    }
    return NULL;
}
static void c_sb_reset(GLuint shader)
{
    CShaderBlocks *s = c_sb_get(shader);
    if (s) s->n = 0;
}
static void c_sb_add(GLuint shader, const char *blk, GLuint bind)
{
    CShaderBlocks *s = c_sb_get(shader);
    if (!s) return;
    for (int i = 0; i < s->n; ++i) if (!strcmp(s->blk[i], blk)) return; /* dedup */
    if (s->n < SSBO_MAX_BINDINGS) {
        strncpy(s->blk[s->n], blk, 31); s->blk[s->n][31] = 0;
        s->bind[s->n] = bind; s->n++;
    }
}

/* helper: identifier char */
static int is_ident_c(int c) { return isalnum(c) || c == '_'; }

/* Remove ONE buffer block matching `blkname` if present; returns 1 if removed.
 * Handles "layout(std140, binding=N) [readonly] buffer NAME { ... } ;",
 * including the #ifdef VK / #else duplicate (collapsed since we only emit the
 * template once and remove every matching declaration). */
static int c_remove_one_block(char **psrc, const char *blkname)
{
    char *src = *psrc;
    char *scan = src;
    for (;;) {
        char *kw = strstr(scan, "buffer");
        if (!kw) return 0;
        char before = (kw == src) ? ' ' : kw[-1];
        char after  = kw[6];
        if (is_ident_c(before) || (!isspace((unsigned char)after) && after != '\0')) {
            scan = kw + 6; continue;
        }
        char *p = kw + 6;
        while (isspace((unsigned char)*p)) ++p;
        size_t bl = strlen(blkname);
        if (strncmp(p, blkname, bl) != 0 || is_ident_c(p[bl])) { scan = kw + 6; continue; }

        /* back up to the 'layout' keyword (or a leading 'readonly') of this decl */
        char *decl_start = kw;
        {
            char *win = kw - 200; if (win < src) win = src;
            char *found = NULL;
            for (char *q = win; q < kw; ++q)
                if (strncmp(q, "layout", 6) == 0) found = q;
            if (found) decl_start = found;
            else {
                char *r = kw; while (r > src && isspace((unsigned char)r[-1])) --r;
                if (r - 8 >= src && strncmp(r - 8, "readonly", 8) == 0) decl_start = r - 8;
            }
        }
        char *brace = strchr(p, '{');
        if (!brace) { scan = kw + 6; continue; }
        char *close = strchr(brace, '}');
        if (!close) { scan = kw + 6; continue; }
        char *semi = close + 1; while (*semi && *semi != ';') ++semi;
        if (*semi == ';') ++semi;

        memmove(decl_start, semi, strlen(semi) + 1);  /* delete [decl_start, semi) */
        return 1;
    }
}

/* whole C step 3: SSBO -> TBO accessor injection + field rewrites */
static char *c_rewrite_ssbo(char *src, GLuint shader)
{
    /* 1) remove each known block's 'buffer' decls (all VK + #else copies); if
     *    present, accumulate its accessor template to splice once. */
    char *accum = (char *)malloc(1); accum[0] = 0; size_t accum_len = 0;

    for (int bi = 0; bi < C_NBLOCKS; ++bi) {
        const char *blk = C_BLOCKS[bi].name;
        int removed_any = 0;
        while (c_remove_one_block(&src, blk)) removed_any = 1;
        if (removed_any) {
            char *tmpl = c_block_template(blk, C_BLOCKS[bi].binding);
            if (tmpl) {
                size_t tl = strlen(tmpl);
                char *na = (char *)realloc(accum, accum_len + tl + 1);
                if (na) { accum = na; memcpy(accum + accum_len, tmpl, tl + 1); accum_len += tl; }
                free(tmpl);
            }
            c_sb_add(shader, blk, C_BLOCKS[bi].binding);
        }
    }

    /* splice accumulated templates right after the #version line */
    if (accum_len > 0) {
        char *insert_at = src;
        char *vp = strstr(src, "#version");
        if (vp) { char *nl = strchr(vp, '\n'); insert_at = nl ? nl + 1 : src; }
        size_t srclen = strlen(src);
        size_t pre = (size_t)(insert_at - src);
        char *grown = (char *)malloc(srclen + accum_len + 1);
        if (grown) {
            memcpy(grown, src, pre);
            memcpy(grown + pre, accum, accum_len);
            memcpy(grown + pre + accum_len, src + pre, srclen - pre + 1);
            free(src);
            src = grown;
        }
    }
    free(accum);

    /* 2) field rewrites: arr[<idx>].field -> fn(int(<idx>)).
     *
     *  CRITICAL: a single array name (e.g. sdata) has several distinct field
     *  rules. When iterating one rule we must SKIP occurrences belonging to a
     *  different field (they are handled by that field's own pass) rather than
     *  abort the whole rule. We track a moving byte-offset cursor `from`
     *  (re-derived after every rewrite, since rewriting reallocates src) and
     *  advance it past each non-matching occurrence. */
    for (int fi = 0; fi < C_NFIELDS; ++fi) {
        const CFieldRule *r = &C_FIELDS[fi];
        size_t arrlen = strlen(r->arr);
        size_t fldlen = strlen(r->field);
        size_t from = 0;

        for (;;) {
            char *hit = NULL;
            char *scan = src + from;
            while ((scan = strstr(scan, r->arr)) != NULL) {
                char before = (scan == src) ? ' ' : scan[-1];
                char *after = scan + arrlen;
                if (is_ident_c(before)) { scan += arrlen; continue; }
                char *ob = after; while (*ob == ' ' || *ob == '\t') ++ob;
                if (*ob != '[') { scan += arrlen; continue; }
                hit = scan; break;
            }
            if (!hit) break;

            size_t hit_off = (size_t)(hit - src);
            char *ob = hit + arrlen; while (*ob == ' ' || *ob == '\t') ++ob; /* at '[' */
            char *cb = strchr(ob, ']');
            if (!cb) break;

            int nested = 0;
            for (char *q = ob + 1; q < cb; ++q) if (*q == '[') { nested = 1; break; }
            if (nested) { from = (size_t)(cb - src) + 1; continue; }

            char idx[128]; size_t il = 0;
            for (char *q = ob + 1; q < cb && il < sizeof(idx) - 1; ++q) {
                if (*q == ' ' || *q == '\t') { if (il == 0) continue; }
                idx[il++] = *q;
            }
            while (il > 0 && (idx[il-1] == ' ' || idx[il-1] == '\t')) --il;
            idx[il] = 0;

            char *match_end = cb + 1;
            if (fldlen > 0) {
                char *f = cb + 1; while (*f == ' ' || *f == '\t') ++f;
                if (strncmp(f, r->field, fldlen) != 0 || is_ident_c(f[fldlen])) {
                    from = (size_t)(cb - src) + 1;   /* different field; skip */
                    continue;
                }
                match_end = f + fldlen;
            }

            char repl[256];
            snprintf(repl, sizeof repl, "%s(int(%s))", r->fn, idx);
            size_t rlen = strlen(repl);
            size_t tail = strlen(match_end);
            char *out = (char *)malloc(hit_off + rlen + tail + 1);
            if (!out) break;
            memcpy(out, src, hit_off);
            memcpy(out + hit_off, repl, rlen);
            memcpy(out + hit_off + rlen, match_end, tail + 1);
            free(src);
            src = out;
            from = hit_off + rlen;
        }
    }

    return src;
}

/* ============================================================================
 * COMPONENT D : shader/program metadata + step 4 strip + post-link replay
 * ========================================================================== */
enum { BIND_BLOCK = 0, BIND_SAMPLER = 1 };
#define D_NAME_MAX   64
#define D_BIND_MAX   48
#define D_ATTACH_MAX 8
#define D_SLOTS      512

typedef struct { int kind; int unit; char name[D_NAME_MAX]; } DBindRec;
typedef struct { GLuint id; int n; DBindRec rec[D_BIND_MAX]; } DShaderMeta;
typedef struct { GLuint id; int n; GLuint attached[D_ATTACH_MAX]; } DProgMeta;

static DShaderMeta d_shaders[D_SLOTS];
static DProgMeta   d_programs[D_SLOTS];

static DShaderMeta *d_shader_find(GLuint id)
{ for (int i = 0; i < D_SLOTS; ++i) if (d_shaders[i].id == id) return &d_shaders[i]; return NULL; }
static DShaderMeta *d_shader_alloc(GLuint id)
{
    DShaderMeta *s = d_shader_find(id);
    if (s) { s->n = 0; return s; }
    for (int i = 0; i < D_SLOTS; ++i) if (d_shaders[i].id == 0) { d_shaders[i].id = id; d_shaders[i].n = 0; return &d_shaders[i]; }
    return NULL;
}
static DProgMeta *d_prog_find(GLuint id)
{ for (int i = 0; i < D_SLOTS; ++i) if (d_programs[i].id == id) return &d_programs[i]; return NULL; }
static DProgMeta *d_prog_alloc(GLuint id)
{
    DProgMeta *p = d_prog_find(id);
    if (p) { p->n = 0; return p; }
    for (int i = 0; i < D_SLOTS; ++i) if (d_programs[i].id == 0) { d_programs[i].id = id; d_programs[i].n = 0; return &d_programs[i]; }
    return NULL;
}

static DShaderMeta *d_rw_current;   /* the shader being rewritten right now */

static void d_add_binding(int kind, const char *name, int unit)
{
    if (!d_rw_current || d_rw_current->n >= D_BIND_MAX) {
        if (d_rw_current && d_rw_current->n >= D_BIND_MAX)
            shim_log("[D] WARN binding record cap hit; raise D_BIND_MAX");
        return;
    }
    for (int i = 0; i < d_rw_current->n; ++i) {
        DBindRec *r = &d_rw_current->rec[i];
        if (r->kind == kind && strncmp(r->name, name, D_NAME_MAX) == 0) { r->unit = unit; return; }
    }
    DBindRec *r = &d_rw_current->rec[d_rw_current->n++];
    r->kind = kind; r->unit = unit;
    strncpy(r->name, name, D_NAME_MAX - 1); r->name[D_NAME_MAX - 1] = 0;
}

static int d_read_ident(char **pp, char *out, int outsz)
{
    char *p = *pp;
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') ++p;
    int i = 0;
    while (is_ident_c((unsigned char)*p) && i < outsz - 1) out[i++] = *p++;
    out[i] = 0; *pp = p; return i > 0;
}

static void d_capture_decl(char *after, int unit)
{
    char *p = after; char tok[D_NAME_MAX];
    if (!d_read_ident(&p, tok, sizeof tok)) return;
    if (strcmp(tok, "uniform") != 0) return;
    if (!d_read_ident(&p, tok, sizeof tok)) return;
    int is_sampler = (strncmp(tok, "sampler", 7) == 0) ||
                     (strncmp(tok, "usampler", 8) == 0) ||
                     (strncmp(tok, "isampler", 8) == 0);
    if (is_sampler) {
        char var[D_NAME_MAX];
        if (d_read_ident(&p, var, sizeof var)) d_add_binding(BIND_SAMPLER, var, unit);
    } else {
        char *q = p; while (*q == ' ' || *q == '\t' || *q == '\n' || *q == '\r') ++q;
        if (*q == '{') d_add_binding(BIND_BLOCK, tok, unit);
    }
}

/* D step 4: strip layout(binding=N) on blocks/samplers, capture name->N */
static void rw_strip_binding(char *src)
{
    char *scan = src;
    for (;;) {
        char *lo = strstr(scan, "layout");
        if (!lo) break;
        char *bracket = lo + 6; while (*bracket == ' ' || *bracket == '\t') ++bracket;
        if (*bracket != '(') { scan = lo + 6; continue; }
        char *open = bracket;
        char *close = strchr(open, ')');
        if (!close) break;

        int has_location = 0, has_binding = 0;
        for (char *c = open + 1; c < close; ++c) {
            if (!has_location && strncmp(c, "location", 8) == 0) has_location = 1;
            if (!has_binding  && strncmp(c, "binding",  7) == 0) has_binding  = 1;
        }
        if (has_location || !has_binding) { scan = close + 1; continue; }

        char *b = open + 1; while (b < close && strncmp(b, "binding", 7) != 0) ++b;
        char *eq = b + 7; while (eq < close && *eq != '=') ++eq;
        char *num = eq + 1; while (num < close && (*num == ' ' || *num == '\t')) ++num;
        int unit = (int)strtol(num, NULL, 10);

        char *del_lo = b;
        char *del_hi = num; while (del_hi < close && isdigit((unsigned char)*del_hi)) ++del_hi;

        char *back = b - 1; while (back > open && (*back == ' ' || *back == '\t')) --back;
        int had_leading_comma = (back > open && *back == ',');
        if (had_leading_comma) {
            del_lo = back;
        } else {
            char *fwd = del_hi; while (fwd < close && (*fwd == ' ' || *fwd == '\t')) ++fwd;
            if (fwd < close && *fwd == ',') del_hi = fwd + 1;
        }

        size_t taillen = strlen(del_hi);
        size_t removed = (size_t)(del_hi - del_lo);
        memmove(del_lo, del_hi, taillen + 1);
        close -= removed;

        int only_ws = 1;
        for (char *c = open + 1; c < close; ++c) if (*c != ' ' && *c != '\t') { only_ws = 0; break; }
        if (only_ws) {
            char *after = close + 1; size_t tl = strlen(after);
            memmove(lo, after, tl + 1);
            d_capture_decl(lo, unit);
            scan = lo;
            continue;
        }
        d_capture_decl(close + 1, unit);
        scan = close + 1;
    }
}

/* ---- E step: strip the `const` qualifier from declarations ----------------
 * Apple's strict GLSL 4.1 compiler rejects `const x = <expr>;` when <expr> is
 * not a constant expression (function calls like linearize3()/textureSize(),
 * reads of varyings, struct field reads). NVIDIA/AMD desktop GL 4.3 (the
 * engine's target) allow this leniently. `const` here is only an optimisation
 * hint, so removing the keyword keeps semantics and fixes "Initializer not
 * allowed" + the cascading "undeclared identifier" errors. Word-boundary
 * checked so it never touches identifiers; harmless on params/true constants. */
static void rw_strip_const(char *src)
{
    char *p = src;
    while ((p = strstr(p, "const")) != NULL) {
        char before = (p == src) ? '\n' : p[-1];
        char after  = p[5];
        int boundary_ok = !(before == '_' || (before >= 'a' && before <= 'z') ||
                            (before >= 'A' && before <= 'Z') ||
                            (before >= '0' && before <= '9'));
        if (boundary_ok && (after == ' ' || after == '\t')) {
            char *e = p + 5;
            while (*e == ' ' || *e == '\t') ++e;   /* eat following whitespace */
            memmove(p, e, strlen(e) + 1);          /* delete "const" + ws run */
            /* p stays; continue scanning from here */
        } else {
            p += 5;
        }
    }
}

/* ---- F step: fix interpolation/storage qualifier order --------------------
 * GLSL requires the interpolation qualifier (flat) BEFORE the storage
 * qualifier (in/out): "flat out". The engine emits "out flat" which NVIDIA/AMD
 * accept but Apple rejects ("interpolation qualifier 'flat' must precede
 * storage qualifiers"). Replacements are length-preserving (in place). */
static void rw_fix_interp_order(char *src)
{
    char *p;
    while ((p = strstr(src, "out flat")) != NULL) memcpy(p, "flat out", 8);
    while ((p = strstr(src, "in flat"))  != NULL) memcpy(p, "flat in", 7);
}

/* The unified pipeline. src is a heap buffer; C may realloc -> return final. */
static char *rw_run_pipeline(char *src, GLuint shader, DShaderMeta *meta)
{
    d_rw_current = meta;
    rw_version(src);
    rw_strip_khr(src);
    rw_strip_const(src);
    rw_fix_interp_order(src);
    src = c_rewrite_ssbo(src, shader);   /* may realloc */
    rw_strip_binding(src);
    d_rw_current = NULL;
    return src;
}

/* ---- D wrapped entry points ---------------------------------------------- */

static GLuint w_glCreateShader(GLenum type)
{
    real_load();
    GLuint id = R.CreateShader ? R.CreateShader(type) : 0;
    if (id) { d_shader_alloc(id); c_sb_reset(id); }
    return id;
}
static void w_glDeleteShader(GLuint id)
{
    real_load();
    DShaderMeta *s = d_shader_find(id); if (s) s->id = 0;
    if (R.DeleteShader) R.DeleteShader(id);
}

static void w_glShaderSource(GLuint shader, GLsizei count,
                             const GLchar *const *strs, const GLint *lengths)
{
    real_load();
    size_t total = 1;
    for (GLsizei i = 0; i < count; ++i) {
        if (!strs || !strs[i]) continue;
        total += (lengths && lengths[i] >= 0) ? (size_t)lengths[i] : strlen(strs[i]);
    }
    char *buf = (char *)malloc(total + 1);
    if (!buf) { if (R.ShaderSource) R.ShaderSource(shader, count, strs, lengths); return; }
    size_t off = 0;
    for (GLsizei i = 0; i < count; ++i) {
        if (!strs || !strs[i]) continue;
        size_t len = (lengths && lengths[i] >= 0) ? (size_t)lengths[i] : strlen(strs[i]);
        memcpy(buf + off, strs[i], len); off += len;
    }
    buf[off] = 0;

    DShaderMeta *meta = d_shader_find(shader); if (!meta) meta = d_shader_alloc(shader);
    if (meta) meta->n = 0;
    c_sb_reset(shader);

    char *out = rw_run_pipeline(buf, shader, meta);

    const GLchar *one = out;
    if (R.ShaderSource) R.ShaderSource(shader, 1, &one, NULL);
    free(out);
}

static void w_glCompileShader(GLuint shader)
{
    real_load();
    if (R.CompileShader) R.CompileShader(shader);
    if (R.GetShaderiv) {
        GLint ok = GL_TRUE;
        R.GetShaderiv(shader, GL_COMPILE_STATUS, &ok);
        if (ok == GL_FALSE) {
            GLint len = 0; R.GetShaderiv(shader, GL_INFO_LOG_LENGTH, &len);
            char *log = (char *)malloc((len > 0 ? len : 1) + 1);
            if (log) {
                GLsizei w = 0;
                if (R.GetShaderInfoLog) R.GetShaderInfoLog(shader, len > 0 ? len : 1, &w, log);
                log[w >= 0 ? w : 0] = 0;
                shim_log("[COMPILE FAIL] shader=%u:\n%s", shader, log);
                free(log);
            }
        }
    }
}

static GLuint w_glCreateProgram(void)
{
    real_load();
    GLuint id = R.CreateProgram ? R.CreateProgram() : 0;
    if (id) d_prog_alloc(id);
    return id;
}
static void w_glDeleteProgram(GLuint id)
{
    real_load();
    DProgMeta *p = d_prog_find(id); if (p) p->id = 0;
    if (R.DeleteProgram) R.DeleteProgram(id);
}

static void w_glAttachShader(GLuint prog, GLuint sh)
{
    real_load();
    if (R.AttachShader) R.AttachShader(prog, sh);
    DProgMeta *pm = d_prog_find(prog); if (!pm) pm = d_prog_alloc(prog);
    if (pm && pm->n < D_ATTACH_MAX) {
        for (int i = 0; i < pm->n; ++i) if (pm->attached[i] == sh) return;
        pm->attached[pm->n++] = sh;
    }
}
static void w_glDetachShader(GLuint prog, GLuint sh)
{
    real_load();
    if (R.DetachShader) R.DetachShader(prog, sh);
    DProgMeta *pm = d_prog_find(prog);
    if (pm) for (int i = 0; i < pm->n; ++i) if (pm->attached[i] == sh) { pm->attached[i] = pm->attached[--pm->n]; break; }
}

/* replay captured UBO/sampler bindings + register C SSBO blocks on this prog */
static void d_apply_bindings(GLuint prog)
{
    DProgMeta *pm = d_prog_find(prog);
    if (!pm) return;

    GLint linked = GL_FALSE;
    if (R.GetProgramiv) R.GetProgramiv(prog, GL_LINK_STATUS, &linked);
    if (linked == GL_FALSE) {
        if (R.GetProgramiv) {
            GLint len = 0; R.GetProgramiv(prog, GL_INFO_LOG_LENGTH, &len);
            char *log = (char *)malloc((len > 0 ? len : 1) + 1);
            if (log) {
                GLsizei w = 0;
                if (R.GetProgramInfoLog) R.GetProgramInfoLog(prog, len > 0 ? len : 1, &w, log);
                log[w >= 0 ? w : 0] = 0;
                shim_log("[LINK FAIL] program=%u:\n%s", prog, log);
                free(log);
            }
        }
        return;
    }

    /* Transfer C SSBO block records from each attached shader to this program. */
    for (int si = 0; si < pm->n; ++si) {
        CShaderBlocks *sb = NULL;
        for (int k = 0; k < c_shader_block_count; ++k)
            if (c_shader_blocks[k].shader == pm->attached[si]) { sb = &c_shader_blocks[k]; break; }
        if (sb) for (int j = 0; j < sb->n; ++j) c_register_block(prog, sb->blk[j], sb->bind[j]);
    }

    /* UBO blocks + samplers: replay via API (de-dup by kind+name across stages).
     * glUniformBlockBinding needs no current program. For samplers prefer
     * glProgramUniform1i (present) so we never disturb GL_CURRENT_PROGRAM. */
    for (int si = 0; si < pm->n; ++si) {
        DShaderMeta *sm = d_shader_find(pm->attached[si]);
        if (!sm) continue;
        for (int ri = 0; ri < sm->n; ++ri) {
            DBindRec *r = &sm->rec[ri];
            int dup = 0;
            for (int sj = 0; sj <= si && !dup; ++sj) {
                DShaderMeta *sm2 = d_shader_find(pm->attached[sj]);
                if (!sm2) continue;
                int rmax = (sj == si) ? ri : sm2->n;
                for (int rj = 0; rj < rmax; ++rj) {
                    DBindRec *r2 = &sm2->rec[rj];
                    if (r2->kind == r->kind && strncmp(r2->name, r->name, D_NAME_MAX) == 0) { dup = 1; break; }
                }
            }
            if (dup) continue;

            if (r->kind == BIND_BLOCK) {
                GLuint idx = R.GetUniformBlockIndex ? R.GetUniformBlockIndex(prog, r->name) : GL_INVALID_INDEX;
                if (idx != GL_INVALID_INDEX && R.UniformBlockBinding)
                    R.UniformBlockBinding(prog, idx, (GLuint)r->unit);
            } else {
                GLint loc = R.GetUniformLocation ? R.GetUniformLocation(prog, r->name) : -1;
                if (loc != -1 && R.ProgramUniform1i)
                    R.ProgramUniform1i(prog, loc, r->unit);
            }
        }
    }

    /* finally, set the SSBO samplerBuffer units + texel-base for this program */
    c_postlink(prog);
}

static void w_glLinkProgram(GLuint prog)
{
    real_load();
    if (R.LinkProgram) R.LinkProgram(prog);
    d_apply_bindings(prog);
}

/* ============================================================================
 * 6. NO-OP STUB for genuinely-absent + non-emulated GL functions
 *
 *  Returned by gl_get_proc when the real symbol is NULL and no component owns
 *  the name. We log the first time each distinct name is stubbed so the
 *  operator can see what the engine tried to use that we have not handled.
 * ========================================================================== */
static char g_stub_seen[64][80];
static int  g_stub_count;

static void gl_noop_stub(void)
{
    /* variadic-agnostic no-op; the engine ignores return for void GL calls.
     * The name was logged at resolve time (see gl_get_proc). */
}

/* per-slot logging stubs: identical no-ops, but each logs its own name the
 * FIRST time the engine actually CALLS it (resolve-time logging cannot tell
 * us which absent functions the render path really depends on). */
static const char *stub_names[160];
static char        stub_fired[160];
static void report_stub(int i)
{
    if (!stub_fired[i]) {
        stub_fired[i] = 1;
        shim_log("[STUB-CALLED] %s (engine actively uses this absent fn!)",
                 stub_names[i] ? stub_names[i] : "?");
    }
}
#include "stubs.h"
static int stub_next;

/* ============================================================================
 * 7. THE RESOLVER  gl_get_proc / gl_get_real
 * ========================================================================== */

static void *open_framework(void)
{
    static void *h;
    if (!h) {
        h = dlopen("/System/Library/Frameworks/OpenGL.framework/OpenGL", RTLD_LAZY | RTLD_GLOBAL);
        if (!h) shim_log("[FATAL] dlopen OpenGL.framework failed: %s", dlerror());
    }
    return h;
}

/* bypass component dispatch -> straight framework symbol (may be NULL) */
static void *gl_get_real(const char *name)
{
    void *h = open_framework();
    if (!h) return NULL;
    return dlsym(h, name);
}

/* ============================================================================
 * COMPONENT E : GL_PRIMITIVE_RESTART_FIXED_INDEX emulation (GL 4.3 -> 4.1)
 *
 *  The engine enables GL_PRIMITIVE_RESTART_FIXED_INDEX (0x8D69, GL 4.3-only).
 *  On 4.1 glEnable rejects it with GL_INVALID_ENUM (the persistent per-frame
 *  0x500 we observed) and restart silently stays OFF -> triangle-strip meshes
 *  (terrain floor, skinned characters) render degenerate/invisible while
 *  plain-triangle paths (sprites, smoke, GUI) look fine.
 *
 *  Translation: classic GL_PRIMITIVE_RESTART (0x8F9D, core 3.1) + a per-draw
 *  glPrimitiveRestartIndex matching the index type's all-ones value, exactly
 *  the semantics FIXED_INDEX hardwires.
 * ========================================================================== */
#define GL_PRIMITIVE_RESTART_FIXED_INDEX 0x8D69
#define GL_PRIMITIVE_RESTART             0x8F9D

typedef void (*PFN_enable)(GLenum);
typedef GLenum (*PFN_geterror2)(void);
typedef void (*PFN_restartindex)(GLuint);
typedef void (*PFN_de)(GLenum,GLsizei,GLenum,const void*);
typedef void (*PFN_dre)(GLenum,GLuint,GLuint,GLsizei,GLenum,const void*);
typedef void (*PFN_debv)(GLenum,GLsizei,GLenum,const void*,GLint);
typedef void (*PFN_dei)(GLenum,GLsizei,GLenum,const void*,GLsizei);

static int    e_restart_fixed;        /* engine wants FIXED_INDEX semantics  */
static GLuint e_restart_last = 0;     /* last index we programmed            */

static void e_fix_restart(GLenum type)
{
    static PFN_restartindex p_pri;
    if (!e_restart_fixed) return;
    if (!p_pri) p_pri = (PFN_restartindex)gl_get_real("glPrimitiveRestartIndex");
    if (!p_pri) return;
    GLuint want = (type == GL_UNSIGNED_SHORT) ? 0xFFFFu
                : (type == GL_UNSIGNED_BYTE)  ? 0xFFu
                                              : 0xFFFFFFFFu;
    if (want != e_restart_last) { p_pri(want); e_restart_last = want; }
}

static void w_glEnable(GLenum cap)
{
    static PFN_enable p_en;
    static PFN_geterror2 p_err2;
    if (!p_en)   p_en   = (PFN_enable)gl_get_real("glEnable");
    if (!p_err2) p_err2 = (PFN_geterror2)gl_get_real("glGetError");
    if (cap == GL_PRIMITIVE_RESTART_FIXED_INDEX) {
        if (!e_restart_fixed) shim_log("[E] translating PRIMITIVE_RESTART_FIXED_INDEX -> classic PRIMITIVE_RESTART");
        e_restart_fixed = 1;
        if (p_en) p_en(GL_PRIMITIVE_RESTART);
        return;
    }
    if (p_en) {
        if (p_err2) while (p_err2()) {}          /* drain pre-existing errors */
        p_en(cap);
        if (p_err2) {
            GLenum err = p_err2();
            if (err) {
                /* log each offending cap once */
                static GLenum seen[16]; static int nseen;
                int i, dup = 0;
                for (i = 0; i < nseen; i++) if (seen[i] == cap) { dup = 1; break; }
                if (!dup && nseen < 16) {
                    seen[nseen++] = cap;
                    shim_log("[E] glEnable(0x%04X) -> GL error 0x%X (unsupported cap, now muted)", cap, err);
                }
            }
        }
    }
}

static void w_glDisable(GLenum cap)
{
    static PFN_enable p_dis;
    if (!p_dis) p_dis = (PFN_enable)gl_get_real("glDisable");
    if (cap == GL_PRIMITIVE_RESTART_FIXED_INDEX) {
        e_restart_fixed = 0;
        if (p_dis) p_dis(GL_PRIMITIVE_RESTART);
        return;
    }
    if (p_dis) p_dis(cap);
}

static void w_glDrawElements(GLenum mode, GLsizei count, GLenum type, const void *idx)
{
    static PFN_de p; if (!p) p = (PFN_de)gl_get_real("glDrawElements");
    e_fix_restart(type); if (p) p(mode, count, type, idx);
}
static void w_glDrawRangeElements(GLenum mode, GLuint s, GLuint e, GLsizei count, GLenum type, const void *idx)
{
    static PFN_dre p; if (!p) p = (PFN_dre)gl_get_real("glDrawRangeElements");
    e_fix_restart(type); if (p) p(mode, s, e, count, type, idx);
}
static void w_glDrawElementsBaseVertex(GLenum mode, GLsizei count, GLenum type, const void *idx, GLint bv)
{
    static PFN_debv p; if (!p) p = (PFN_debv)gl_get_real("glDrawElementsBaseVertex");
    e_fix_restart(type); if (p) p(mode, count, type, idx, bv);
}
static void w_glDrawElementsInstanced(GLenum mode, GLsizei count, GLenum type, const void *idx, GLsizei n)
{
    static PFN_dei p; if (!p) p = (PFN_dei)gl_get_real("glDrawElementsInstanced");
    e_fix_restart(type); if (p) p(mode, count, type, idx, n);
}
static void w_glDrawElementsInstancedBaseVertexE(GLenum mode, GLsizei count, GLenum type, const void *idx, GLsizei n, GLint bv)
{
    static PFN_deia p; if (!p) p = (PFN_deia)gl_get_real("glDrawElementsInstancedBaseVertex");
    e_fix_restart(type); if (p) p(mode, count, type, idx, n, bv);
}

/* component ownership table: name -> wrapper. Centralized so all four
 * components and the shared VAO/shader lifecycle are dispatched from one place. */
typedef struct { const char *name; void *fn; } WrapEntry;

static const WrapEntry g_wraps[] = {
    /* --- shared VAO / attribute / buffer lifecycle (A+B+C use the table) --- */
    { "glBindVertexArray",            (void*)w_glBindVertexArray },
    { "glGenVertexArrays",            (void*)w_glGenVertexArrays },
    { "glDeleteVertexArrays",         (void*)w_glDeleteVertexArrays },
    { "glBindBuffer",                 (void*)w_glBindBuffer },
    { "glVertexAttribPointer",        (void*)w_glVertexAttribPointer },
    { "glVertexAttribIPointer",       (void*)w_glVertexAttribIPointer },
    { "glVertexAttribLPointer",       (void*)w_glVertexAttribLPointer },
    { "glEnableVertexAttribArray",    (void*)w_glEnableVertexAttribArray },
    { "glDisableVertexAttribArray",   (void*)w_glDisableVertexAttribArray },
    { "glVertexAttribDivisor",        (void*)w_glVertexAttribDivisor },

    /* --- Component B: separate-format vertex model (ABSENT on 4.1) --- */
    { "glVertexAttribFormat",         (void*)w_glVertexAttribFormat },
    { "glVertexAttribIFormat",        (void*)w_glVertexAttribIFormat },
    { "glVertexAttribLFormat",        (void*)w_glVertexAttribLFormat },
    { "glVertexAttribBinding",        (void*)w_glVertexAttribBinding },
    { "glBindVertexBuffer",           (void*)w_glBindVertexBuffer },
    { "glBindVertexBuffers",          (void*)w_glBindVertexBuffers },
    { "glVertexBindingDivisor",       (void*)w_glVertexBindingDivisor },
    { "glVertexArrayBindingDivisor",  (void*)w_glVertexArrayBindingDivisor },

    /* --- Component A: base_instance + multidraw (ABSENT on 4.1) --- */
    { "glMultiDrawElementsIndirect",  (void*)w_glMultiDrawElementsIndirect },
    { "glMultiDrawArraysIndirect",    (void*)w_glMultiDrawArraysIndirect },
    { "glDrawElementsIndirect",       (void*)w_glDrawElementsIndirect },
    { "glDrawArraysIndirect",         (void*)w_glDrawArraysIndirect },
    { "glDrawElementsInstancedBaseInstance",            (void*)w_glDrawElementsInstancedBaseInstance },
    { "glDrawElementsInstancedBaseVertexBaseInstance",  (void*)w_glDrawElementsInstancedBaseVertexBaseInstance },
    { "glDrawArraysInstancedBaseInstance",              (void*)w_glDrawArraysInstancedBaseInstance },

    /* --- Component C: SSBO bind interception --- */
    { "glBindBufferBase",             (void*)w_glBindBufferBase },
    { "glBindBufferRange",            (void*)w_glBindBufferRange },

    /* --- Component C: SSBO buffer-target remap (uploads must not be lost) --- */
    { "glBufferData",                 (void*)w_glBufferData },
    { "glBufferSubData",              (void*)w_glBufferSubData },
    { "glMapBufferRange",             (void*)w_glMapBufferRange },
    { "glMapBuffer",                  (void*)w_glMapBuffer },
    { "glUnmapBuffer",                (void*)w_glUnmapBuffer },
    { "glFlushMappedBufferRange",     (void*)w_glFlushMappedBufferRange },
    { "glCopyBufferSubData",          (void*)w_glCopyBufferSubData },
    { "glGetBufferSubData",           (void*)w_glGetBufferSubData2 },
    { "glGetBufferParameteriv",       (void*)w_glGetBufferParameteriv2 },

    /* --- Component E: primitive restart fixed-index translation --- */
    { "glEnable",                     (void*)w_glEnable },
    { "glDisable",                    (void*)w_glDisable },
    { "glDrawElements",               (void*)w_glDrawElements },
    { "glDrawRangeElements",          (void*)w_glDrawRangeElements },
    { "glDrawElementsBaseVertex",     (void*)w_glDrawElementsBaseVertex },
    { "glDrawElementsInstanced",      (void*)w_glDrawElementsInstanced },
    { "glDrawElementsInstancedBaseVertex", (void*)w_glDrawElementsInstancedBaseVertexE },

    /* --- Component D: shader/program lifecycle + rewrite + replay --- */
    { "glCreateShader",               (void*)w_glCreateShader },
    { "glDeleteShader",               (void*)w_glDeleteShader },
    { "glShaderSource",               (void*)w_glShaderSource },
    { "glCompileShader",              (void*)w_glCompileShader },
    { "glCreateProgram",              (void*)w_glCreateProgram },
    { "glDeleteProgram",              (void*)w_glDeleteProgram },
    { "glAttachShader",               (void*)w_glAttachShader },
    { "glDetachShader",               (void*)w_glDetachShader },
    { "glLinkProgram",                (void*)w_glLinkProgram },
};
#define N_WRAPS (int)(sizeof(g_wraps)/sizeof(g_wraps[0]))

void *gl_get_proc(const char *name)
{
    if (!name) return NULL;

    /* 1) component-owned wrapper? */
    for (int i = 0; i < N_WRAPS; ++i)
        if (strcmp(g_wraps[i].name, name) == 0) return g_wraps[i].fn;

    /* 2) real framework symbol */
    void *real = gl_get_real(name);
    if (real) return real;

    /* 3) genuinely absent + not emulated -> per-slot logging no-op stub
     * (logs the name again on FIRST CALL, so we learn which absent functions
     * the render path actually depends on, not just which were resolved). */
    int seen = 0;
    for (int i = 0; i < g_stub_count; ++i) if (strncmp(g_stub_seen[i], name, 79) == 0) { seen = 1; break; }
    if (!seen && g_stub_count < 64) { strncpy(g_stub_seen[g_stub_count], name, 79); g_stub_seen[g_stub_count][79] = 0; g_stub_count++; }
    if (!seen) shim_log("[STUB] absent + unemulated GL function requested: %s -> no-op", name);
    if (stub_next < 160) {
        stub_names[stub_next] = strdup(name);
        return (void*)stub_table[stub_next++];
    }
    return (void*)gl_noop_stub;
}

#ifndef JH_REWRITE_TEST   /* the offline rewrite test needs none of the interpose/SDL/ctor code */

/* ============================================================================
 * 8. INTERPOSE dlsym  (the engine resolves glXGetProcAddress via dlsym)
 *
 *  When the engine dlsym's "glXGetProcAddress" (absent on macOS) we return our
 *  gl_get_proc. All other names pass through to the real dlsym.
 * ========================================================================== */
static void *my_dlsym(void *handle, const char *symbol)
{
    if (symbol) {
        if (strcmp(symbol, "glXGetProcAddress") == 0 ||
            strcmp(symbol, "glXGetProcAddressARB") == 0) {
            shim_log("[dlsym] intercepted %s -> gl_get_proc resolver", symbol);
            return (void*)gl_get_proc;
        }
        /* The engine resolves LEGACY GL entry points (glEnable, glDrawElements,
         * ...) via plain dlsym -- only modern ones go through glXGetProcAddress.
         * Route any GL symbol we wrap through the same ownership table so
         * components see ALL traffic, not just the glX-resolved subset. */
        if (symbol[0] == 'g' && symbol[1] == 'l' &&
            symbol[2] >= 'A' && symbol[2] <= 'Z') {
            int i;
            for (i = 0; i < N_WRAPS; i++) {
                if (strcmp(g_wraps[i].name, symbol) == 0) {
                    shim_log("[dlsym] wrapped legacy-resolved %s", symbol);
                    return g_wraps[i].fn;
                }
            }
        }
    }
    return dlsym(handle, symbol);
}

/* ============================================================================
 * 9. INTERPOSE SDL_GL_SetAttribute  (clamp 4.3 -> 4.1 core)
 *
 *  SDL3: bool SDL_GL_SetAttribute(SDL_GLAttr attr, int value).
 *  SDL_GLAttr ordinals (verified against SDL_video.h in the linked
 *  SDL3.framework on this machine): MAJOR_VERSION=17, MINOR_VERSION=18.
 *  We clamp minor 3->1 (4.3 -> 4.1), which is the verified working path; the
 *  engine already requests CORE profile so PROFILE_MASK is left untouched.
 * ========================================================================== */
#define JH_SDL_GL_CONTEXT_MAJOR_VERSION 17
#define JH_SDL_GL_CONTEXT_MINOR_VERSION 18

extern int SDL_GL_SetAttribute(int attr, int value);  /* real, from SDL3.framework (bool->int ABI) */

static int my_SDL_GL_SetAttribute(int attr, int value)
{
    int v = value;
    if (attr == JH_SDL_GL_CONTEXT_MINOR_VERSION) {
        if (value >= 2) { shim_log("[SDL] clamp GL minor %d -> 1 (4.1 core)", value); v = 1; }
    }
    if (attr == JH_SDL_GL_CONTEXT_MAJOR_VERSION) {
        if (value > 4) { shim_log("[SDL] clamp GL major %d -> 4", value); v = 4; }
    }
    return SDL_GL_SetAttribute(attr, v);
}

/* ============================================================================
 * 9b. INTERPOSE SDL_GL_SwapWindow  (frame probe: prove non-black rendering)
 *
 *  At swap time the back buffer holds the finished frame. We glReadPixels a
 *  small center region, scan for any non-black pixel, and log a verdict every
 *  N frames plus any GL error. This is the objective "is it actually drawing?"
 *  signal, independent of the engine's own log.
 * ========================================================================== */
#define GL_RGBA     0x1908
#define GL_VIEWPORT 0x0BA2
typedef GLenum (*PFN_geterror)(void);
typedef void   (*PFN_readpixels)(GLint,GLint,GLsizei,GLsizei,GLenum,GLenum,void*);

extern void SDL_GL_SwapWindow(void *window);

static unsigned long g_frame;
static void frame_probe(void)
{
    static PFN_geterror   p_err;
    static PFN_readpixels p_read;
    static PFN_getintv    p_getiv;
    if (!p_read) {
        p_err   = (PFN_geterror)  gl_get_real("glGetError");
        p_read  = (PFN_readpixels)gl_get_real("glReadPixels");
        p_getiv = (PFN_getintv)   gl_get_real("glGetIntegerv");
    }
    if (!p_read || !p_getiv) return;

    GLenum acc_err = 0, e;
    if (p_err) while ((e = p_err()) != 0) acc_err = e;   /* drain prior errors */

    GLint vp[4] = {0,0,0,0};
    p_getiv(GL_VIEWPORT, vp);
    int W = vp[2] > 0 ? vp[2] : 1512, H = vp[3] > 0 ? vp[3] : 982;
    int rw = 96, rh = 96;
    int rx = (W - rw) / 2, ry = (H - rh) / 2;
    if (rx < 0) rx = 0; if (ry < 0) ry = 0;

    unsigned char *buf = (unsigned char*)calloc((size_t)rw * rh, 4);
    if (!buf) return;
    p_read(rx, ry, rw, rh, GL_RGBA, GL_UNSIGNED_BYTE, buf);
    GLenum read_err = p_err ? p_err() : 0;

    unsigned long nonblack = 0, maxv = 0, sum = 0;
    for (size_t i = 0; i < (size_t)rw * rh; i++) {
        unsigned r = buf[i*4], g = buf[i*4+1], b = buf[i*4+2];
        unsigned m = r > g ? (r > b ? r : b) : (g > b ? g : b);
        if (m > 8) nonblack++;
        if (m > maxv) maxv = m;
        sum += m;
    }
    free(buf);
    shim_log("[FRAME %lu] center %dx%d @(%d,%d): non-black px=%lu/%d maxChan=%lu avg=%lu  glErr(drawphase)=0x%x readErr=0x%x",
             g_frame, rw, rh, rx, ry, nonblack, rw*rh, maxv, sum/((unsigned long)rw*rh),
             acc_err, read_err);
}

static void my_SDL_GL_SwapWindow(void *window)
{
    g_frame++;
    if (g_frame <= 3 || g_frame % 120 == 0) frame_probe();
    SDL_GL_SwapWindow(window);
}

/* ============================================================================
 * 10. __DATA,__interpose tables
 * ========================================================================== */
typedef struct { const void *replacement; const void *replacee; } interpose_t;

__attribute__((used)) static const interpose_t g_interposers[]
__attribute__((section("__DATA,__interpose"))) = {
    { (const void*)my_dlsym,               (const void*)dlsym },
    { (const void*)my_SDL_GL_SetAttribute, (const void*)SDL_GL_SetAttribute },
    { (const void*)my_SDL_GL_SwapWindow,   (const void*)SDL_GL_SwapWindow },
};

/* ============================================================================
 * 11. CONSTRUCTOR (best-effort early init / banner)
 * ========================================================================== */
__attribute__((constructor))
static void jh_shim_init(void)
{
    shim_log("[init] jh_gl41_shim constructor; resolver=%p", (void*)gl_get_proc);
    open_framework();
}

#endif /* !JH_REWRITE_TEST */

/* ============================================================================
 * 12. OFFLINE REWRITE TEST  (compiled only with -DJH_REWRITE_TEST)
 *
 *  Reads a shader on stdin (already including a "#version 430\n" prelude as the
 *  engine assembles it), runs ONLY the text pipeline (no GL needed), and writes
 *  the rewritten GLSL to stdout. Lets the operator diff transforms against the
 *  dumped shaders without launching the game.
 *
 *  Build:  clang -arch x86_64 -DJH_REWRITE_TEST jh_gl41_shim.c -o /tmp/rwtest
 * ========================================================================== */
#ifdef JH_REWRITE_TEST
int main(void)
{
    size_t cap = 1 << 16, len = 0;
    char *buf = (char *)malloc(cap);
    int c;
    while ((c = fgetc(stdin)) != EOF) {
        if (len + 1 >= cap) { cap *= 2; buf = (char *)realloc(buf, cap); }
        buf[len++] = (char)c;
    }
    buf[len] = 0;

    DShaderMeta meta; memset(&meta, 0, sizeof meta); meta.id = 1;
    char *out = rw_run_pipeline(buf, 1, &meta);
    fputs(out, stdout);

    fprintf(stderr, "---- captured bindings (%d) ----\n", meta.n);
    for (int i = 0; i < meta.n; ++i)
        fprintf(stderr, "  %-7s %-28s unit=%d\n",
                meta.rec[i].kind == BIND_BLOCK ? "BLOCK" : "SAMPLER",
                meta.rec[i].name, meta.rec[i].unit);
    CShaderBlocks *sb = c_sb_get(1);
    if (sb) { fprintf(stderr, "---- SSBO blocks (%d) ----\n", sb->n);
        for (int i = 0; i < sb->n; ++i) fprintf(stderr, "  %s @binding %u\n", sb->blk[i], sb->bind[i]); }
    free(out);
    return 0;
}
#endif
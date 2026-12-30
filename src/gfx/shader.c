/* shader.c: owns GLSL program compile and link behind one version prelude. */

#include <assert.h>
#include <stdio.h>
#include <string.h>

#ifdef __EMSCRIPTEN__
#include <emscripten/html5_webgl.h>
#endif

#include "gl.h"
#include "nn3d/shader.h"

enum {
    /* ARB and KHR share the completion token, absent in some core headers. */
    SHADER_COMPLETION_STATUS = 0x91B1,
    SHADER_SOURCE_BYTES = 8192,
    SHADER_LOG_BYTES = 1024,
    SHADER_PARTS = 2,
    SHADER_ATTRIB_POSITION = 0,
    SHADER_ATTRIB_NORMAL = 1,
    SHADER_ATTRIB_UV = 2,
    SHADER_ATTRIB_TANGENT = 3
};

/* The GLSL dialect line every stage starts with. Sources carry no #version
 * so one body compiles as desktop GLSL 3.30 and as GLSL ES 3.00 (WebGL 2). */
#if defined(__EMSCRIPTEN__)
static const char SHADER_PRELUDE[] = "#version 300 es\nprecision highp float;\n";
#else
static const char SHADER_PRELUDE[] = "#version 330 core\n";
#endif

/* Propagates any non-OK status. Permitted only in functions that acquire nothing. */
#define SHADER_TRY(expr)                        \
    do {                                        \
        shader_status_t shader_try_s_ = (expr); \
        if (shader_try_s_ != SHADER_OK)         \
            return shader_try_s_;               \
    } while (0)

/* Reads a whole text file into buf. Fails with SHADER_ERR_FILE when it
 * cannot be read and SHADER_ERR_LIMIT when it is empty or does not fit. */
static shader_status_t shader_read(const char *path, char *buf, size_t buf_len);

/* Check the current context before using the optional completion query. */
static bool shader_has_parallel(void);

/* Populate an empty job from borrowed sources. Release partial handles on failure. */
static shader_status_t shader_submit(shader_job_t *job, const char *vertex, const char *fragment);

/* Queue a stage from the borrowed source. Zero means the driver refused creation. */
static uint32_t shader_compile(uint32_t stage, const char *source);

/* Start linking the program owned by the submitted job without querying results. */
static void shader_link(const shader_job_t *job);

/* Transfer a successful link into out. Release all failed objects on error. */
static shader_status_t shader_finish(shader_job_t *job, shader_t *out);

/* Recover the original stage or link error from a completed failed job. */
static shader_status_t shader_diagnose(const shader_job_t *job);

/* Report the compiler log for a failed stage. */
static bool shader_has_error(uint32_t stage);

/* Writes a GL info log. The log is the foreign compiler's only error channel. */
static void shader_log_text(const char *label, const char *text, int32_t len);

shader_t shader_empty(void)
{
    return (shader_t){ .program = 0 };
}

shader_status_t shader_build(shader_t *out_shader, const char *vert_source,
                             const char *frag_source)
{
    if (out_shader == NULL || vert_source == NULL || frag_source == NULL)
        return SHADER_ERR_ARG;
    *out_shader = shader_empty();

    shader_job_t job = {0};
    shader_status_t status = shader_submit(&job, vert_source, frag_source);
    if (status != SHADER_OK)
        return status;
    return shader_finish(&job, out_shader);
}

shader_status_t shader_job_submit(shader_job_t *job, const char *vertex, const char *fragment)
{
    if (!job || job->program || job->vertex || job->fragment || !vertex || !fragment)
        return SHADER_ERR_ARG;
    job->parallel = shader_has_parallel();
    return shader_submit(job, vertex, fragment);
}

shader_status_t shader_job_poll(shader_job_t *job, shader_t *out)
{
    if (!job || !job->program || !job->vertex || !job->fragment || !out || out->program)
        return SHADER_ERR_ARG;
    if (job->parallel) {
        GLint complete = GL_FALSE;
        glGetProgramiv(job->program, SHADER_COMPLETION_STATUS, &complete);
        if (!complete)
            return SHADER_PENDING;
    }
    return shader_finish(job, out);
}

void shader_job_deinit(shader_job_t *job)
{
    if (!job)
        return;
    if (job->program) {
#ifdef __EMSCRIPTEN__
        /* Chrome can query a deleted pending link on the next WebGL call.
         * Synchronize cancellations only. Successful polls transfer their handle. */
        if (job->parallel) {
            GLint linked = GL_FALSE;
            glGetProgramiv(job->program, GL_LINK_STATUS, &linked);
        }
#endif
        glDeleteProgram(job->program);
    }
    if (job->vertex)
        glDeleteShader(job->vertex);
    if (job->fragment)
        glDeleteShader(job->fragment);
    *job = (shader_job_t){0};
}

shader_status_t shader_build_files(shader_t *out_shader, const char *vert_path,
                                   const char *frag_path)
{
    char vert_source[SHADER_SOURCE_BYTES];
    char frag_source[SHADER_SOURCE_BYTES];

    if (out_shader == NULL || vert_path == NULL || frag_path == NULL)
        return SHADER_ERR_ARG;
    *out_shader = shader_empty();
    SHADER_TRY(shader_read(vert_path, vert_source, sizeof(vert_source)));
    SHADER_TRY(shader_read(frag_path, frag_source, sizeof(frag_source)));
    return shader_build(out_shader, vert_source, frag_source);
}

void shader_use(shader_t shader)
{
    glUseProgram((GLuint)shader.program);
}

int32_t shader_uniform(shader_t shader, const char *name)
{
    if (name == NULL || shader.program == 0)
        return -1;
    return (int32_t)glGetUniformLocation((GLuint)shader.program, name);
}

void shader_deinit(shader_t *shader)
{
    if (shader == NULL)
        return;
    if (shader->program != 0)
        glDeleteProgram((GLuint)shader->program);
    *shader = shader_empty();
}

static shader_status_t shader_read(const char *path, char *buf, size_t buf_len)
{
    FILE *file = fopen(path, "r");

    assert(buf_len > 1);
    if (file == NULL)
        return SHADER_ERR_FILE;

    size_t count = fread(buf, 1, buf_len - 1, file);
    bool failed = ferror(file) != 0;
    fclose(file);
    if (failed)
        return SHADER_ERR_FILE;
    if (count == 0 || count == buf_len - 1)
        return SHADER_ERR_LIMIT;
    buf[count] = '\0';
    return SHADER_OK;
}

static bool shader_has_parallel(void)
{
#ifdef __EMSCRIPTEN__
    return emscripten_webgl_enable_extension(emscripten_webgl_get_current_context(),
                                             "KHR_parallel_shader_compile");
#else
    GLint count = 0;
    glGetIntegerv(GL_NUM_EXTENSIONS, &count);
    for (GLint i = 0; i < count; ++i) {
        const char *name = (const char *)glGetStringi(GL_EXTENSIONS, (GLuint)i);
        if (name && (strcmp(name, "GL_ARB_parallel_shader_compile") == 0 ||
                     strcmp(name, "GL_KHR_parallel_shader_compile") == 0))
            return true;
    }
    return false;
#endif
}

static shader_status_t shader_submit(shader_job_t *job, const char *vertex, const char *fragment)
{
    assert(job && !job->program);
    assert(vertex && fragment);
    job->vertex = shader_compile(GL_VERTEX_SHADER, vertex);
    job->fragment = shader_compile(GL_FRAGMENT_SHADER, fragment);
    if (!job->vertex || !job->fragment) {
        shader_job_deinit(job);
        return SHADER_ERR_COMPILE;
    }
    job->program = glCreateProgram();
    if (!job->program) {
        shader_job_deinit(job);
        return SHADER_ERR_LINK;
    }
    shader_link(job);
    return SHADER_OK;
}

static uint32_t shader_compile(uint32_t stage, const char *source)
{
    assert(source);
    assert(stage == GL_VERTEX_SHADER || stage == GL_FRAGMENT_SHADER);
    GLuint shader = glCreateShader(stage);
    if (!shader)
        return 0;
    const GLchar *parts[SHADER_PARTS] = { SHADER_PRELUDE, source };
    glShaderSource(shader, SHADER_PARTS, parts, NULL);
    glCompileShader(shader);
    return shader;
}

static void shader_link(const shader_job_t *job)
{
    assert(job && job->program);
    assert(job->vertex && job->fragment);
    GLuint program = job->program;
    glAttachShader(program, job->vertex);
    glAttachShader(program, job->fragment);
    glBindAttribLocation(program, SHADER_ATTRIB_POSITION, "a_position");
    glBindAttribLocation(program, SHADER_ATTRIB_NORMAL, "a_normal");
    glBindAttribLocation(program, SHADER_ATTRIB_UV, "a_uv");
    glBindAttribLocation(program, SHADER_ATTRIB_TANGENT, "a_tangent");
    glLinkProgram(program);
}

static shader_status_t shader_finish(shader_job_t *job, shader_t *out)
{
    assert(job && job->program);
    assert(out && !out->program);
    GLint linked = GL_FALSE;
    glGetProgramiv(job->program, GL_LINK_STATUS, &linked);
    shader_status_t status = SHADER_OK;
    if (linked) {
        out->program = job->program;
        job->program = 0;
    } else {
        status = shader_diagnose(job);
    }
    shader_job_deinit(job);
    return status;
}

static shader_status_t shader_diagnose(const shader_job_t *job)
{
    assert(job && job->program);
    assert(job->vertex && job->fragment);
    if (shader_has_error(job->vertex) || shader_has_error(job->fragment))
        return SHADER_ERR_COMPILE;
    GLsizei len = 0;
    char log[SHADER_LOG_BYTES];
    glGetProgramInfoLog(job->program, SHADER_LOG_BYTES, &len, log);
    shader_log_text("link", log, (int32_t)len);
    return SHADER_ERR_LINK;
}

static bool shader_has_error(uint32_t stage)
{
    assert(stage);
    GLint compiled = GL_FALSE;
    glGetShaderiv(stage, GL_COMPILE_STATUS, &compiled);
    if (compiled)
        return false;
    GLsizei len = 0;
    char log[SHADER_LOG_BYTES];
    glGetShaderInfoLog(stage, SHADER_LOG_BYTES, &len, log);
    shader_log_text("shader", log, (int32_t)len);
    return true;
}

static void shader_log_text(const char *label, const char *text, int32_t len)
{
    if (len <= 0)
        return;
    fprintf(stderr, "%s: %s\n", label, text);
}

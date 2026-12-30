#ifndef NN_SHADER_H
#define NN_SHADER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    SHADER_OK = 0,
    SHADER_PENDING = 1,
    SHADER_ERR_ARG = -1,
    SHADER_ERR_FILE = -2,
    SHADER_ERR_LIMIT = -3,
    SHADER_ERR_COMPILE = -4,
    SHADER_ERR_LINK = -5
} shader_status_t;

/* program is the GL program name. Zero is empty. */
typedef struct {
    uint32_t program;
} shader_t;

/* Zero-initialize before submission. A nonzero program owns two attached stages.
 * parallel indicates support for the nonblocking completion query in this context. */
typedef struct {
    uint32_t program;
    uint32_t vertex;
    uint32_t fragment;
    bool parallel;
} shader_job_t;

/* Empty program handle. */
shader_t shader_empty(void);

/* Compiles and links a program from two source strings. Sources carry no
 * #version line: the module prepends the dialect for the platform, GLSL
 * 3.30 core on desktop and GLSL ES 3.00 on the web. Use in/out and
 * texture(). Binds a_position, a_normal, and a_uv to 0, 1, and 2.
 * Fails with SHADER_ERR_ARG on NULL, SHADER_ERR_COMPILE on a shader error,
 * SHADER_ERR_LINK when the program will not link. Errors leave *out_shader
 * empty and the compiler log on stderr. */
shader_status_t shader_build(shader_t *out_shader, const char *vert_source,
                             const char *frag_source);

/* Submit both stages and link on the current context. Sources can be released on
 * return. Reject NULL or occupied storage. Creation failure leaves the job empty.
 * Keep each job on its submitting context through final poll or cancellation. */
shader_status_t shader_job_submit(shader_job_t *job, const char *vertex, const char *fragment);

/* Poll once per frame into an empty shader. SHADER_PENDING leaves both unchanged.
 * Without parallel compilation the first poll may block. Success transfers the program
 * to out. Compile or link failure clears the job. Invalid arguments preserve it. */
shader_status_t shader_job_poll(shader_job_t *job, shader_t *out);

/* Cancel a submitted job. May wait for a WebGL link. Safe on NULL or empty storage. */
void shader_job_deinit(shader_job_t *job);

/* Reads two source files and builds them like shader_build.
 * Also fails with SHADER_ERR_FILE when a file is missing and
 * SHADER_ERR_LIMIT when a file is empty or does not fit the buffer. */
shader_status_t shader_build_files(shader_t *out_shader, const char *vert_path,
                                   const char *frag_path);

/* Makes the program current. */
void shader_use(shader_t shader);

/* Returns the uniform location. -1 when the name is absent. */
int32_t shader_uniform(shader_t shader, const char *name);

/* Deletes the program. Safe on an empty handle. */
void shader_deinit(shader_t *shader);

#endif /* NN_SHADER_H */

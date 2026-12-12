#include <nn3d/mat.h>
#include <stdint.h>
#include <stddef.h>
typedef struct { mat4_t clip; float radius; } query_t;
__declspec(dllexport) size_t batch(const query_t *queries, size_t count, uint8_t *flags, size_t reps)
{
    size_t total = 0;
    for (size_t n = 0; n < reps; ++n) {
        for (size_t i = 0; i < count; ++i) {
            bool visible = mat_is_sphere_visible(queries[i].clip,queries[i].radius);
            flags[i] = (uint8_t)visible;
            total += (size_t)visible;
        }
    }
    return total;
}

#ifndef NN_HOST_INTERNAL_H
#define NN_HOST_INTERNAL_H

#include "nn3d/host.h"

/* A closed sibling awaiting replacement. Its allocated path belongs to the stage. */
typedef struct {
    char *path;
} host_stage_t;

/* Write the sibling and leave the destination untouched. On success the caller
 * must pass the stage to host_finish_file exactly once. */
host_status_t host_stage_file(host_stage_t *stage, const char *path, const void *data, size_t size);

/* Consume a stage, removing the sibling if it could not replace the target. */
host_status_t host_finish_file(host_stage_t *stage, const char *path);

#endif /* NN_HOST_INTERNAL_H */

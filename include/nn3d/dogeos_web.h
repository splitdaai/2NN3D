#ifndef NN_DOGEOS_WEB_H
#define NN_DOGEOS_WEB_H

#include "nn3d/dogeos.h"

/* Bind one required caller-owned session per Emscripten module to its page host.
 * NULL gives ERR_ARG. A missing or already bound host gives UNAVAILABLE.
 * Poll normally on the game thread. Keep storage alive until dogeos_web_deinit. */
dogeos_status_t dogeos_web_init(dogeos_t *session);

/* Invalidate page callbacks before clearing the bound session. NULL is harmless. */
void dogeos_web_deinit(dogeos_t *session);

#endif /* NN_DOGEOS_WEB_H */

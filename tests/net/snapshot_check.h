#ifndef NN_TEST_SNAPSHOT_CHECK_H
#define NN_TEST_SNAPSHOT_CHECK_H

#include <stdio.h>
#include <stdlib.h>

/* Print the failing expression once, including the source for both test executables. */
#define CHECK(expr)                                                                \
    do {                                                                           \
        if (!(expr)) {                                                             \
            fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr);               \
            exit(EXIT_FAILURE);                                                    \
        }                                                                          \
    } while (0)

#endif

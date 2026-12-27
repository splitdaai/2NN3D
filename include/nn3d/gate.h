#ifndef NN_GATE_H
#define NN_GATE_H

#include <stdbool.h>
#include <stddef.h>

#include "nn3d/vec.h"

enum {
    GATE_LINE_BYTES = 256,      /* Longest record, excluding the line ending. */
    GATE_TEXT_BYTES = 64 * 1024 /* Longest file. */
};

typedef enum {
    GATE_OK = 0,
    GATE_ERR_ARG = -1,
    GATE_ERR_IO = -2,
    GATE_ERR_SIZE = -3,
    GATE_ERR_RECORD = -4,
    GATE_ERR_VALUE = -5,
    GATE_ERR_CAPACITY = -6,
    GATE_ERR_COUNT = -7
} gate_status_t;

/* A flat disc that counts flight along its facing. Facing has unit length. */
typedef struct {
    vec3_t center;
    vec3_t facing;
} gate_t;

/* Before reading, set gates to storage for capacity records and radius_m to a positive
 * distance. Reading sets the gates and count. Expected is the exact number of gates the
 * game needs, or zero for any number from 1 through capacity. The storage is borrowed. */
typedef struct {
    gate_t *gates;
    size_t capacity;
    size_t expected;
    size_t count;
    float radius_m;
} gate_course_t;

/* Progress through a course. Start from zero, or call gate_restart. */
typedef struct {
    size_t next;      /* Equals the course's count after the last gate. */
    double elapsed_s; /* Stops at the moment of the last crossing. */
    double gate_s;    /* When the latest gate was crossed, for split times. */
} gate_run_t;

/* The straight line covered in dt_s seconds, such as one step of flight_step. */
typedef struct {
    vec3_t from;
    vec3_t to;
    float dt_s;
} gate_move_t;

/* Read exactly bytes of text without a terminating zero. Each line holds
 *   gate x y z fx fy fz
 * with a center in metres and the direction of flight, which need not have unit length.
 * Blank lines and text after # are ignored. LF and CRLF both work. Gates may face any way and lie
 * anywhere. Failure leaves the course and its gates unchanged. line may be NULL. It
 * receives the first bad line from 1, the line after the text when gates are missing, or
 * zero for other failures and success. */
gate_status_t gate_read(gate_course_t *course, size_t *line, const char *text, size_t bytes);

/* As gate_read, for a file of up to GATE_TEXT_BYTES. */
gate_status_t gate_read_file(gate_course_t *course, size_t *line, const char *path);

/* A static description of a status for diagnostics. */
const char *gate_message(gate_status_t status);

/* Go back to the first gate and zero the clock. NULL is harmless. */
void gate_restart(gate_run_t *run);

/* True after the last gate. False for NULL. */
bool gate_is_finished(const gate_course_t *course, const gate_run_t *run);

/* Pass every gate that this move crosses in order. A gate counts when the move goes from
 * behind its plane to on or past it, along its facing, within the radius including the rim.
 * Arriving exactly on the plane counts, so leaving it in the next move does not count again.
 * Reverse travel, a move along the plane and no motion never count. When one move crosses
 * several gates, each must be strictly later along the line than the one before it.
 * A finished run no longer changes. A course that was not read, or a nonfinite move or
 * negative time, returns ERR_ARG without a change. */
gate_status_t gate_advance(const gate_course_t *course, gate_run_t *run, gate_move_t move);

#endif /* NN_GATE_H */

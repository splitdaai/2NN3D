#ifndef NN_TEST_H
#define NN_TEST_H

#include <stdbool.h>

#include "nn3d/physics.h"

/* test.h: the shared harness and one entry per suite. Every suite links
 * only nn3d_core, so the whole run needs no window and no GPU. */

/* Records a failure under name when ok is false. Returns ok, so a suite
 * can stop early when a setup step fails. */
bool test_check(bool ok, const char *name);

/* True when two floats match within the shared tolerance. */
bool test_near(float value, float expect);

/* True when two vectors match within the shared tolerance. */
bool test_near_vec(vec3_t value, vec3_t expect);

/* Number of failed checks so far. */
int test_failures(void);

/* Writes "<dir>/<name>" into buf, which holds PATH_BYTES. False when it
 * does not fit. */
bool test_path(char *buf, const char *dir, const char *name);

/* Writes text to a new file. False when the file cannot be written. */
bool test_write_text(const char *path, const char *text);

/* Adds a root node at position. False when the scene refuses it. */
bool test_add_root(scene_t *scene, size_t *out_node, vec3_t position);

void test_replay_run(const char *dir);
void test_settings_run(void);
void test_perf_run(void);
void test_hud_run(void);
void test_shadow_run(void);
void test_frame_run(void);
void test_interpolation_run(void);
void test_scene_run(void);
void test_timestep_run(void);
void test_input_run(void);
void test_quat_run(void);
void test_ease_run(void);
void test_camera_run(void);
void test_control_run(const char *dir);
void test_physics_run(void);

/* The file suites write their fixtures into dir. */
void test_terrain_run(const char *dir);
void test_particle_run(void);

void test_mesh_run(const char *dir);

#endif /* NN_TEST_H */

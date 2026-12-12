/* test_main.c: the test harness and the entry that runs every suite. */

#include <stdio.h>

#include "nn3d/path.h"
#include "test.h"

static const float TEST_EPS = 0.02f;

static int test_failed = 0;

bool test_check(bool ok, const char *name)
{
    if (!ok) {
        fprintf(stderr, "FAIL %s\n", name);
        test_failed += 1;
    }
    return ok;
}

bool test_near(float value, float expect)
{
    float gap = value - expect;

    return gap <= TEST_EPS && gap >= -TEST_EPS;
}

bool test_near_vec(vec3_t value, vec3_t expect)
{
    return vec_near(value, expect, TEST_EPS);
}

int test_failures(void)
{
    return test_failed;
}

bool test_path(char *buf, const char *dir, const char *name)
{
    return path_join(buf, (size_t)PATH_BYTES, dir, name) == PATH_OK;
}

bool test_write_text(const char *path, const char *text)
{
    FILE *file = fopen(path, "w");

    if (file == NULL)
        return false;

    bool wrote = fputs(text, file) >= 0;
    bool closed = fclose(file) == 0;
    return wrote && closed;
}

bool test_add_root(scene_t *scene, size_t *out_node, vec3_t position)
{
    if (scene_add(scene, out_node, NN_NONE) != SCENE_OK)
        return false;
    return scene_set_position(scene, *out_node, position) == SCENE_OK;
}

/* Deviation: the C runtime requires int main. argv[1] is the directory
 * the file suites may write fixtures into; it defaults to the current one. */
int main(int argc, char **argv)
{
    const char *dir = argc > 1 ? argv[1] : ".";

    test_replay_run(dir);
    test_settings_run();
    test_perf_run();
    test_hud_run();
    test_shadow_run();
    test_frame_run();
    test_interpolation_run();
    test_scene_run();
    test_timestep_run();
    test_input_run();
    test_quat_run();
    test_ease_run();
    test_camera_run();
    test_control_run(dir);
    test_particle_run();
    test_physics_run();
    test_terrain_run(dir);
    test_mesh_run(dir);
    if (test_failures() != 0) {
        fprintf(stderr, "%d checks failed\n", test_failures());
        return 1;
    }
    printf("ok\n");
    return 0;
}

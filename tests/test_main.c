/* test_main.c: the test harness and the entry that runs every suite. */

#include <stdio.h>

#include "nn3d/path.h"
#include "test.h"

static const float TEST_EPS = 0.02f;

/* Exercise motion and placement on heightfields, then cloth on a moving mount. dir holds
 * image fixtures. */
static void test_ground(const char *dir);

static int test_failed = 0;

/* Exercise model loaders, static world placement and asset packs. */
static void test_assets(const char *dir);

/* Exercise the renderer's headless calculations using the shared failure count. */
static void test_rendering(void);

/* Exercise movement and rollback against the same simulated body, then free flight
 * through checkpoint gates. */
static void test_controllers(const char *dir);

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

static void test_ground(const char *dir)
{
    test_physics_run();
    test_spatial_run();
    test_terrain_run(dir);
    test_wheel_run();
    test_windsock_run();
}

/* Deviation: the C runtime requires int main. argv[1] is the directory
 * the file suites may write fixtures into; it defaults to the current one. */
int main(int argc, char **argv)
{
    const char *dir = argc > 1 ? argv[1] : ".";

    test_replay_run(dir);
    test_settings_run();
    test_utf8_run();
    test_mixer_run();
    test_perf_run();
    test_gpu_schedule_run();
    test_quality_run();
    test_hud_run();
    test_menu_run();
    test_rendering();
    test_frame_run();
    test_interpolation_run();
    test_scene_run();
    test_queue_run();
    test_depth_run();
    test_scatter_run();
    test_timestep_run();
    test_input_run();
    test_quat_run();
    test_ease_run();
    test_animation_run();
    test_rig_run();
    test_camera_run();
    test_controllers(dir);
    test_particle_run();
    test_ground(dir);
    test_mesh_run(dir);
    test_assets(dir);
    if (test_failures() != 0) {
        fprintf(stderr, "%d checks failed\n", test_failures());
        return 1;
    }
    printf("ok\n");
    return 0;
}

static void test_assets(const char *dir)
{
    test_world_run(dir);
    test_gltf_run(dir);
    test_morph_run();
    test_asset_pack_run(dir);
    test_ktx_run();
}

static void test_rendering(void)
{
    test_shadow_run();
    test_render_graph_run();
    test_render_samples_run();
    test_calibration_run();
    test_planar_run();
    test_color_run();
    test_appearance_run();
    test_daylight_run();
    test_light_run();
    test_indirect_run();
}

static void test_controllers(const char *dir)
{
    test_control_run(dir);
    test_vehicle_run();
    test_control_replay_run();
    test_flight_run();
    test_gate_run(dir);
}

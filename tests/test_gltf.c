/* Checks glTF decoding and scene placement without a graphics context. */

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/core/gltf_import.h"
#include "nn3d/gltf.h"
#include "nn3d/path.h"
#include "test.h"

enum { GLTF_TEST_BOX_CAPACITY = 2048 };

static const char GLTF_TEST_TRIANGLE[] = NN3D_TEST_ROOT "/fuzz/corpus/gltf/triangle.gltf";
static const char GLTF_TEST_BLOCK[] = NN3D_TEST_ROOT "/assets/gltf/block.glb";
static const char GLTF_TEST_PAIR[] = NN3D_TEST_ROOT "/assets/gltf/pair.gltf";
static const char GLTF_TEST_NAMED[] = NN3D_TEST_ROOT "/assets/gltf/named.gltf";
static const char GLTF_TEST_BOX[] = NN3D_TEST_ROOT "/assets/gltf/Box.glb";
static const char GLTF_TEST_MARKER[] = NN3D_TEST_ROOT "/assets/gltf/marker.glb";
static const char GLTF_TEST_MISSING[] =
    "{\"asset\":{\"version\":\"2.0\"},\"nodes\":[{}],"
    "\"buffers\":[{\"uri\":\"absent-geometry.bin\",\"byteLength\":36}]}";

typedef struct {
    const char *json;
    gltf_status_t status;
    const char *label;
} gltf_test_case_t;

static const gltf_test_case_t GLTF_TEST_INVALID[] = {
    {
        /* Three interleaved vertices with normals and UVs, followed by indices 0, 1, 255. */
        .json = "{\"asset\":{\"version\":\"2.0\"},\"nodes\":[{\"mesh\":0}],"
                "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0,"
                "\"NORMAL\":1,\"TEXCOORD_0\":2},\"indices\":3}]}],"
                "\"buffers\":[{\"byteLength\":99,\"uri\":\"data:application/octet-stream;base64,"
                "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAIA/AAAAAAAAAAAAAIA/AAAAAAAAAAAAAAAA"
                "AAAAAAAAgD8AAIA/AAAAAAAAAAAAAIA/AAAAAAAAAAAAAAAAAACAPwAAAAAAAIA/AAH/\"}],"
                "\"bufferViews\":[{\"buffer\":0,\"byteLength\":96,\"byteStride\":32},"
                "{\"buffer\":0,\"byteOffset\":96,\"byteLength\":3}],"
                "\"accessors\":[{\"bufferView\":0,\"componentType\":5126,\"count\":3,"
                "\"type\":\"VEC3\"},{\"bufferView\":0,\"componentType\":5126,\"count\":3,"
                "\"type\":\"VEC3\",\"byteOffset\":12},{\"bufferView\":0,\"componentType\":5126,"
                "\"count\":3,\"type\":\"VEC2\",\"byteOffset\":24},{\"bufferView\":1,"
                "\"componentType\":5121,\"type\":\"SCALAR\",\"count\":3}]}",
        .status = GLTF_ERR_FORMAT, .label = "index 255 exceeds three vertices with normals and UVs"
    },
    {
        /* The float fits in the view. Its address is two bytes off alignment. */
        .json = "{\"asset\":{\"version\":\"2.0\"},\"nodes\":[{}],"
                "\"buffers\":[{\"byteLength\":6,\"uri\":\"data:;base64,AAAAAAAA\"}],"
                "\"bufferViews\":[{\"buffer\":0,\"byteLength\":6}],"
                "\"accessors\":[{\"bufferView\":0,\"byteOffset\":2,\"componentType\":5126,"
                "\"type\":\"SCALAR\",\"count\":1}]}",
        .status = GLTF_ERR_FORMAT, .label = "misaligned float accessor in an aligned view"
    },
    {
        .json = "{\"asset\":{\"version\":\"2.0\"},\"nodes\":[{}],"
                "\"buffers\":[{\"byteLength\":6,\"uri\":\"data:;base64,AAAAAAAA\"}],"
                "\"bufferViews\":[{\"buffer\":0,\"byteOffset\":2,\"byteLength\":4}],"
                "\"accessors\":[{\"bufferView\":0,\"componentType\":5126,"
                "\"type\":\"SCALAR\",\"count\":1}]}",
        .status = GLTF_ERR_FORMAT, .label = "misaligned view with a zero-offset float accessor"
    },
#if SIZE_MAX > UINT32_MAX
    {
        /* A four-byte stride times (count - 1) wraps to zero on 64-bit hosts. */
        .json = "{\"asset\":{\"version\":\"2.0\"},\"nodes\":[{}],"
                "\"buffers\":[{\"byteLength\":4,\"uri\":\"data:;base64,AAAAAA==\"}],"
                "\"bufferViews\":[{\"buffer\":0,\"byteLength\":4}],"
                "\"accessors\":[{\"bufferView\":0,\"type\":\"SCALAR\",\"componentType\":5126,"
                "\"count\":4611686018427387905}]}",
        .status = GLTF_ERR_FORMAT, .label = "unused strided accessor exceeds 64-bit range"
    },
#endif
    {
        /* Adding offset and length would put the end of the view at byte 4 on wasm32. */
        .json = "{\"asset\":{\"version\":\"2.0\"},\"nodes\":[{}],"
                "\"buffers\":[{\"byteLength\":4,\"uri\":\"data:;base64,AAAAAA==\"}],"
                "\"bufferViews\":[{\"buffer\":0,\"byteOffset\":4294967292,\"byteLength\":8}]}",
        .status = GLTF_ERR_FORMAT, .label = "unused view exceeds 32-bit range"
    },
    {
        .json = "{\"asset\":{\"version\":\"2.0\"},\"nodes\":[{\"translation\":[0,0,0],"
                "\"matrix\":[1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1]}]}",
        .status = GLTF_ERR_FORMAT, .label = "node cannot combine matrix and translation"
    },
    {
        .json = "{\"asset\":{\"version\":\"2.0\"},\"nodes\":[{}],"
                "\"buffers\":[{\"byteLength\":8,\"uri\":\"data:;base64,AAAAAAAAAAA=\"}],"
                "\"bufferViews\":[{\"buffer\":0,\"byteLength\":1},"
                "{\"buffer\":0,\"byteOffset\":4,\"byteLength\":4}],"
                "\"accessors\":[{\"type\":\"SCALAR\",\"componentType\":5126,\"count\":1,"
                "\"sparse\":{\"count\":1,\"indices\":{\"bufferView\":0,\"componentType\":5121},"
                "\"values\":{\"bufferView\":1}}}]}",
        .status = GLTF_ERR_UNSUPPORTED, .label = "sparse accessor"
    },
    {
        .json = "{\"asset\":{\"version\":\"2.0\"},\"buffers\":[{\"byteLength\":36}],"
                "\"bufferViews\":[{\"buffer\":0,\"byteLength\":36}],"
                "\"accessors\":[{\"bufferView\":0,\"type\":\"VEC3\",\"componentType\":5126,"
                "\"count\":4}]}",
        .status = GLTF_ERR_FORMAT, .label = "accessor exceeds view"
    },
    {
        .json = "{\"asset\":{\"version\":\"2.0\"},\"buffers\":[{\"byteLength\":36}],"
                "\"bufferViews\":[{\"buffer\":0,\"byteLength\":36,\"byteOffset\":4}]}",
        .status = GLTF_ERR_FORMAT, .label = "view exceeds buffer"
    },
    {
        .json = "{\"asset\":{\"version\":\"2.0\"},\"nodes\":[{\"children\":[1]},"
                "{\"children\":[0]}]}",
        .status = GLTF_ERR_FORMAT, .label = "cyclic node graph"
    },
    {
        .json = "{\"asset\":{\"version\":\"2.0\"},"
                "\"extensionsRequired\":[\"KHR_draco_mesh_compression\"]}",
        .status = GLTF_ERR_UNSUPPORTED, .label = "required mesh compression"
    },
    {
        .json = "{\"asset\":{\"version\":\"2.0\"},\"images\":[{\"uri\":\"texture.ktx2\"}]}",
        .status = GLTF_ERR_UNSUPPORTED, .label = "unsupported image"
    },
    {
        .json = "{\"asset\":{\"version\":\"2.0\"},\"nodes\":[{}],"
                "\"images\":[{\"uri\":\"data:image/png;base64,"
                "iVBORw0KGgoAAAANSUhEUgAAEAEAAAABCAIAAAA+gZcVAAAAI0lEQVR4nO3BAQ0AAADCoPdPbQ43"
                "oAAAAAAAAAAAAAAAgAcDMAQAAfU3Lf4AAAAASUVORK5CYII=\"}]}",
        .status = GLTF_ERR_LIMIT, .label = "4097 by 1 PNG exceeds the image width limit"
    },
    {
        .json = "{\"asset\":{\"version\":\"2.0\"},\"images\":[{\"uri\":\"pair.bin\"}],"
                "\"nodes\":[{}]}",
        .status = GLTF_ERR_FILE, .label = "memory import never opens external images"
    }
};

typedef struct {
    const char *label;
    float strength;
    float expected_strength;
    gltf_status_t expected_status;
    int texcoord;
    bool separate;
    bool transformed;
} gltf_occlusion_case_t;

static const gltf_occlusion_case_t GLTF_OCCLUSION_CASES[] = {
    {.label = "packed occlusion takes its strength from the authored map",
     .strength = 0.75f, .expected_strength = 0.75f},
    {.label = "a separate base-color texture cannot supply packed occlusion",
     .strength = 0.75f, .separate = true},
    {.label = "packed occlusion ignores a different UV set",
     .strength = 0.75f, .texcoord = 1},
    {.label = "packed occlusion ignores a texture transform",
     .strength = 0.75f, .transformed = true},
    {.label = "packed occlusion accepts strength zero"},
    {.label = "packed occlusion accepts strength one", .strength = 1, .expected_strength = 1},
    {.label = "packed occlusion rejects negative strength",
     .strength = -0.5f, .expected_status = GLTF_ERR_FORMAT},
    {.label = "packed occlusion rejects strength above one",
     .strength = 1.5f, .expected_status = GLTF_ERR_FORMAT}
};

/* Checks geometry from interleaved vertices with 8-bit indices. */
static void test_gltf_triangle(scene_t *scene);

/* Checks the world frame after adding a child-first hierarchy beneath a rotated parent. */
static void test_gltf_hierarchy(scene_t *scene, const gltf_asset_t *asset);

/* Rebuild a borrowed Blender primitive without its authored tangents. */
static void test_gltf_marker_frames(const gltf_mesh_t *part);

/* Checks file-relative resources and the second primitive's identity attachment. */
static void test_gltf_pair(scene_t *scene);

/* A hole below the parent cannot satisfy a partial placement. */
static void test_gltf_capacity(scene_t *scene, const gltf_asset_t *asset);

/* Place the same named hierarchy twice and check independent references. */
static void test_gltf_names(scene_t *scene);

/* Resolve a duplicate name by placement order and verify its parent. */
static bool test_gltf_pin(const gltf_instance_t *instance, size_t *slot);

/* Match complete, decoded names within the public byte limit. */
static void test_gltf_name_limits(const gltf_instance_t *instance);

/* Checks the textured GPU fixture's 32-bit indices and embedded PNG. */
static void test_gltf_block(void);

/* Exercises a matrix node and 16-bit indices in the Khronos sample. */
static void test_gltf_box(scene_t *scene);

/* Imports a GLB at an odd address, as it might appear inside a packed file. */
static void test_gltf_unaligned(void);

/* Pins the Blender export's authored tangents and multi-material hierarchy. */
static void test_gltf_marker(void);

/* Decode the scalar clearcoat and transmission extensions on a triangle. */
static void test_gltf_layers(void);

/* Import incomplete occlusion views through the public file entry point. */
static void test_gltf_occlusion_without_index(void);

/* Checks byte limits against the small two-primitive fixture. */
static void test_gltf_budgets(void);

/* Reject malformed factors and unsupported UV sets before reading the primitive. */
static void test_gltf_bad_material(cgltf_data *data, size_t bytes);

/* Reject unsupported texture layers only when required by the borrowed document. */
static void test_gltf_layer_maps(cgltf_data *data, size_t bytes);

/* Check the base material fallback for optional maps in the borrowed document. */
static void test_gltf_optional_layers(const cgltf_data *data, size_t bytes, const char *label);

/* Exercise packed occlusion alongside a distinct base-color texture. */
static void test_gltf_occlusion(cgltf_data *data, size_t bytes);

/* Check the decoded material or rejection for one case. */
static void test_gltf_occlusion_case(const cgltf_data *data, size_t bytes,
                                     const gltf_occlusion_case_t *expected);

/* Checks the total decoded geometry budget across primitives. */
static void test_gltf_mesh_budget(const cgltf_data *data, size_t bytes, gltf_status_t expected);

/* Checks each image against the remaining RGBA byte budget. */
static void test_gltf_image_budget(const cgltf_data *data, size_t bytes, gltf_status_t expected);

/* Exercises input failures without exposing a partial asset. */
static void test_gltf_failures(const char *dir);

void test_gltf_run(const char *dir)
{
    /* Keep the shared scene off the WebAssembly stack. */
    scene_t *scene = calloc(1, sizeof(*scene));
    if (!test_check(scene != NULL, "allocate glTF test scene"))
        return;
    test_gltf_triangle(scene);
    test_gltf_pair(scene);
    test_gltf_names(scene);
    test_gltf_block();
    test_gltf_box(scene);
    test_gltf_unaligned();
    test_gltf_marker();
    test_gltf_layers();
    test_gltf_occlusion_without_index();
    test_gltf_budgets();
    free(scene);
    test_gltf_failures(dir);
}

static void test_gltf_triangle(scene_t *scene)
{
    gltf_asset_t *asset = NULL;
    gltf_status_t status = gltf_asset_create(&asset, GLTF_TEST_TRIANGLE);
    if (!test_check(status == GLTF_OK, "embedded triangle imports"))
        return;
    gltf_info_t info = gltf_asset_info(asset);
    test_check(info.nodes == 2 && info.meshes == 1 && info.materials == 1 && info.images == 1,
               "embedded triangle counts");
    const gltf_mesh_t *mesh = gltf_asset_mesh(asset, 0);
    if (test_check(mesh && mesh->cpu.vertex_count == 3 && mesh->cpu.index_count == 3,
                   "triangle geometry")) {
        mesh_vertex_t tip = mesh->cpu.vertices[2];
        test_check(tip.py == 1 && tip.nz == 1 && tip.v == 0.75f, "interleaved flat triangle");
        mesh_tangent_t frame = tip.tangent;
        test_check(frame.w == -1 && frame.x == 1 && frame.y == 0 && frame.z == 0,
                   "generated tangent follows U with green facing up the image");
        test_check(test_near_vec(mesh->material.tint, vec_make(0.85f, 0.495f, 0.51f)),
                   "base colour factor multiplies texture");
        for (size_t i = 0; i < GLTF_MAP_COUNT; i++)
            test_check(mesh->maps[i].image == 0, "all maps share one source image");
        scene_material_t material = mesh->material;
        test_check(material.ggx && material.metallic == 0.625f && material.roughness == 0.375f &&
                   material.normal_scale == 0.5f, "import GGX factors and normal scale");
        test_check(material.occlusion_strength == 0.75f,
                   "import packed ambient occlusion with the authored strength");
        test_check(material.emissive_strength == 1 &&
                   test_near_vec(material.emissive, vec_make(0.125f, 0.25f, 0.5f)),
                   "glTF emission uses linear RGB factors");
    }
    test_gltf_hierarchy(scene, asset);
    gltf_asset_destroy(asset);
}

static void test_gltf_hierarchy(scene_t *scene, const gltf_asset_t *asset)
{
    test_check(scene_init(scene) == SCENE_OK, "clear glTF test scene");
    size_t root = NN_NONE;
    if (!test_check(test_add_root(scene, &root, vec_make(3, 0, 0)), "create glTF anchor"))
        return;
    quat_t turn = { .imaginary = { .y = 1 } };
    test_check(scene_set_rotation(scene, root, turn) == SCENE_OK, "turn +Z front toward -Z");
    gltf_placement_t place = { .parent = root };
    size_t needed = 0;
    gltf_status_t status = gltf_scene_add(scene, &needed, asset, place);
    if (!test_check(status == GLTF_OK && needed == 2 && scene->count == 3, "attach hierarchy"))
        return;
    scene_update(scene);
    mat4_t world = scene->nodes[2].world;
    test_check(scene->nodes[1].parent == root && scene->nodes[2].parent == 1, "parent first");
    test_check(scene->nodes[2].pose == SCENE_POSE_TRS && scene->nodes[2].position.z == 2,
               "retain editable local translation");
    test_check(test_near_vec(mat_translation(world), vec_make(2, 0, -4)), "inherited TRS");
    vec3_t front = mat_mul_dir(world, vec_make(0, 0, 1));
    test_check(test_near_vec(front, vec_make(0, 0, -2)), "scaled glTF front faces engine -Z");
}

static void test_gltf_pair(scene_t *scene)
{
    gltf_asset_t *asset = NULL;
    gltf_status_t status = gltf_asset_create(&asset, GLTF_TEST_PAIR);
    if (!test_check(status == GLTF_OK, "relative binary buffer and escaped PNG path"))
        return;
    gltf_info_t info = gltf_asset_info(asset);
    test_check(info.nodes == 2 && info.slots == 3 && info.meshes == 2, "split primitives");
    const gltf_mesh_t *generated = gltf_asset_mesh(asset, 0);
    const gltf_mesh_t *authored = gltf_asset_mesh(asset, 1);
    if (test_check(generated && generated->cpu.vertex_count == 3, "generated triangle")) {
        mesh_tangent_t frame = generated->cpu.vertices[0].tangent;
        test_check(frame.w == 1 && frame.x == 0 && frame.y == 1 && frame.z == 0,
                   "mirrored UVs produce a right-handed glTF frame");
    }
    if (test_check(authored && authored->cpu.vertex_count == 3, "authored triangle")) {
        test_check(authored->cpu.vertices[0].tangent.w == -1,
                   "authored tangent retains negative handedness");
        test_check(authored->material.metallic == 1 && authored->material.roughness == 1,
                   "missing glTF material supplies a rough metal");
        for (size_t i = 0; i < GLTF_MAP_COUNT; i++)
            test_check(nn_is_none(authored->maps[i].image), "missing material has no maps");
    }
    test_check(scene_init(scene) == SCENE_OK, "clear glTF test scene");
    size_t needed = 0;
    gltf_placement_t place = { .parent = NN_NONE };
    status = gltf_scene_add(scene, &needed, asset, place);
    if (test_check(status == GLTF_OK && scene->count == 3, "attach both primitives")) {
        scene_update(scene);
        test_check(scene->nodes[2].parent == 1 &&
                   test_near_vec(mat_translation(scene->nodes[2].world), vec_make(1, 0, 4)),
                   "second primitive inherits first transform");
        test_check(scene->nodes[1].material.tint.y == 0.495f &&
                   scene->nodes[2].material.tint.y == 1, "independent primitive materials");
    }
    test_gltf_capacity(scene, asset);
    gltf_asset_destroy(asset);
}

static void test_gltf_capacity(scene_t *scene, const gltf_asset_t *asset)
{
    test_check(scene_init(scene) == SCENE_OK, "clear glTF test scene");
    size_t anchor = NN_NONE;
    for (size_t i = 0; i < SCENE_MAX_NODES - 2; i++) {
        if (!test_check(scene_add(scene, &anchor, NN_NONE) == SCENE_OK, "fill scene"))
            return;
    }
    test_check(scene_remove(scene, 0) == SCENE_OK, "leave a hole below the anchor");
    scene_t *before = malloc(sizeof(*before));
    if (!test_check(before != NULL, "allocate original scene"))
        return;
    memcpy(before, scene, sizeof(*before));
    size_t needed = 0;
    gltf_instance_t instance = {0};
    gltf_placement_t place = { .parent = anchor, .instance = &instance };
    gltf_status_t status = gltf_scene_add(scene, &needed, asset, place);
    test_check(status == GLTF_ERR_CAPACITY && needed == 3, "report all slots needed");
    test_check(memcmp(scene, before, sizeof(*scene)) == 0, "no partial placement");
    test_check(!instance.asset && !instance.scene, "no partial name index");
    free(before);
}

static void test_gltf_names(scene_t *scene)
{
    gltf_asset_t *asset = NULL;
    if (!test_check(scene_init(scene) == SCENE_OK, "clear named scene") ||
        !test_check(gltf_asset_create(&asset, GLTF_TEST_NAMED) == GLTF_OK, "load named nodes"))
        return;
    gltf_instance_t first = {0};
    gltf_instance_t second = {0};
    gltf_placement_t place = {.parent = NN_NONE, .instance = &first};
    size_t needed = 0;
    gltf_status_t a = gltf_scene_add(scene, &needed, asset, place);
    place.instance = &second;
    gltf_status_t b = gltf_scene_add(scene, &needed, asset, place);
    size_t left = NN_NONE;
    size_t right = NN_NONE;
    if (test_check(a == GLTF_OK && b == GLTF_OK, "two named placements") &&
        test_gltf_pin(&first, &left) && test_gltf_pin(&second, &right)) {
        test_check(left != right, "same pin name reaches distinct placements");
        test_gltf_name_limits(&first);
        size_t reused = NN_NONE;
        test_check(scene_remove(scene, left) == SCENE_OK &&
                   scene_add(scene, &reused, NN_NONE) == SCENE_OK && reused == left,
                   "reuse the first pin slot");
        nn_ref_t ref = {0};
        test_check(gltf_instance_find(&first, &ref, "pin") == GLTF_ERR_SCENE &&
                   nn_ref_is_none(ref), "do not retarget a stale pin to another node");
        test_check(gltf_instance_find(&second, &ref, "pin") == GLTF_OK && ref.slot == right,
                   "second placement survives removal in the first");
    }
    gltf_asset_destroy(asset);
}

static bool test_gltf_pin(const gltf_instance_t *instance, size_t *slot)
{
    nn_ref_t pin = {0};
    nn_ref_t hinge = {0};
    const scene_t *scene = instance->scene;
    if (!test_check(gltf_instance_find(instance, &pin, "pin") == GLTF_OK &&
                    gltf_instance_find(instance, &hinge, "hinge") == GLTF_OK &&
                    scene_resolve_ref(scene, slot, pin) == SCENE_OK, "resolve nested pin"))
        return false;
    return test_check(scene->nodes[*slot].parent == hinge.slot &&
                      scene->nodes[*slot].position.x == 2,
                      "first pin in placement order precedes its lower document index sibling");
}

static void test_gltf_name_limits(const gltf_instance_t *instance)
{
    nn_ref_t ref = {0};
    test_check(gltf_instance_find(instance, &ref, "piv\xc3\xb4t") == GLTF_OK,
               "match an escaped JSON name by decoded bytes");
    test_check(gltf_instance_find(instance, &ref, "pin-\xf0\x9f\x93\x8d-top") == GLTF_OK,
               "match an escaped surrogate pair as one UTF-8 scalar inside a name");
    test_check(gltf_instance_find(instance, &ref, "Pin") == GLTF_ERR_MISSING &&
               nn_ref_is_none(ref), "wrong case clears the previous result");
    test_check(gltf_instance_find(instance, &ref, "") == GLTF_ERR_ARG,
               "reject an empty query even with unnamed nodes");
    test_check(gltf_instance_find(instance, &ref, "lone-\xed\xa0\xbd") == GLTF_ERR_MISSING,
               "omit an unpaired surrogate");
    test_check(gltf_instance_find(instance, &ref, "wide-\xef\xbc\x81\xc3\xa9") == GLTF_OK,
               "decode adjacent non-surrogate escapes independently");
    test_check(gltf_instance_find(instance, &ref, "unplaced") == GLTF_ERR_MISSING,
               "nodes outside the chosen scene have no placement");
    test_check(gltf_instance_find(instance, &ref, "port") == GLTF_ERR_MISSING,
               "embedded NUL cannot alias a shorter name");
    char name[GLTF_NODE_NAME_BYTES];
    memset(name, 'a', sizeof(name));
    name[sizeof(name) - 1] = '\0';
    test_check(gltf_instance_find(instance, &ref, name) == GLTF_OK, "maximum node name");
    memset(name, 'b', sizeof(name) - 1);
    test_check(gltf_instance_find(instance, &ref, name) == GLTF_ERR_MISSING,
               "never index a truncated node name");
    name[sizeof(name) - 1] = 'b';
    test_check(gltf_instance_find(instance, &ref, name) == GLTF_ERR_LIMIT &&
               nn_ref_is_none(ref), "stop at the end of a full query buffer");
}

static void test_gltf_block(void)
{
    gltf_asset_t *asset = NULL;
    gltf_status_t status = gltf_asset_create(&asset, GLTF_TEST_BLOCK);
    if (!test_check(status == GLTF_OK, "textured binary block"))
        return;
    const gltf_mesh_t *mesh = gltf_asset_mesh(asset, 0);
    test_check(mesh && mesh->cpu.index_count == 36 && mesh->maps[GLTF_MAP_BASE_COLOR].image == 0,
               "32-bit block indices and embedded image");
    test_check(gltf_asset_mesh(asset, 1) == NULL, "invalid primitive index");
    const gltf_image_t *image = gltf_asset_image(asset, 0);
    test_check(image && image->width_px == 2 && image->height_px == 2 &&
               image->pixels && image->pixels[0] == 255 && image->pixels[1] == 170 &&
               image->pixels[2] == 85 && image->pixels[3] == 255, "top-left block texel");
    test_check(gltf_asset_image(asset, 1) == NULL, "invalid image index");
    gltf_asset_destroy(asset);
}

static void test_gltf_box(scene_t *scene)
{
    gltf_asset_t *asset = NULL;
    gltf_status_t status = gltf_asset_create(&asset, GLTF_TEST_BOX);
    if (!test_check(status == GLTF_OK, "Khronos Box imports"))
        return;
    gltf_info_t info = gltf_asset_info(asset);
    test_check(info.nodes == 2 && info.meshes == 1 && info.materials == 1, "Box counts");
    const gltf_mesh_t *mesh = gltf_asset_mesh(asset, 0);
    test_check(mesh && mesh->cpu.vertex_count == 24 && mesh->cpu.index_count == 36 &&
               mesh->cpu.indices[0] < 24 && mesh->material.tint.x == 0.8f, "Box primitive");
    test_check(scene_init(scene) == SCENE_OK, "clear glTF test scene");
    size_t needed = 0;
    gltf_placement_t place = { .parent = NN_NONE };
    status = gltf_scene_add(scene, &needed, asset, place);
    gltf_asset_destroy(asset);
    if (test_check(status == GLTF_OK && scene->count == 2, "place Box")) {
        scene_update(scene);
        test_check(test_near_vec(mat_up_axis(scene->nodes[1].world), vec_make(0, 0, -1)),
                   "Box inherits its parent's matrix after asset release");
    }
}

static void test_gltf_unaligned(void)
{
    uint8_t *bytes = malloc(GLTF_TEST_BOX_CAPACITY + 1);
    if (!test_check(bytes != NULL, "allocate Box bytes"))
        return;
    FILE *file = fopen(GLTF_TEST_BOX, "rb");
    if (!test_check(file != NULL, "open Box bytes")) {
        free(bytes);
        return;
    }
    size_t size = fread(bytes + 1, 1, GLTF_TEST_BOX_CAPACITY, file);
    bool complete = feof(file) && !ferror(file);
    int closed = fclose(file);
    if (!test_check(complete && size && closed == 0, "read complete Box bytes")) {
        free(bytes);
        return;
    }
    gltf_asset_t *asset = NULL;
    gltf_status_t status = gltf_asset_create_memory(&asset, bytes + 1, size);
    free(bytes);
    const gltf_mesh_t *mesh = gltf_asset_mesh(asset, 0);
    test_check(status == GLTF_OK && mesh && mesh->cpu.index_count == 36 &&
               mesh->cpu.vertex_count == 24, "unaligned Box imports from memory");
    gltf_asset_destroy(asset);
}

static void test_gltf_marker(void)
{
    gltf_asset_t *asset = NULL;
    gltf_status_t status = gltf_asset_create(&asset, GLTF_TEST_MARKER);
    if (!test_check(status == GLTF_OK, "Blender marker imports"))
        return;
    gltf_info_t info = gltf_asset_info(asset);
    test_check(info.nodes == 2 && info.meshes == 7 && info.materials == 4 && info.slots == 7,
               "Blender marker counts");
    for (size_t i = 0; i < info.meshes; i++)
        test_gltf_marker_frames(gltf_asset_mesh(asset, i));
    gltf_asset_destroy(asset);
}

static void test_gltf_marker_frames(const gltf_mesh_t *part)
{
    if (!test_check(part && part->cpu.vertex_count, "marker primitive has vertices"))
        return;
    gltf_mesh_t generated = *part;
    size_t bytes = part->cpu.vertex_count * sizeof(mesh_vertex_t);
    generated.cpu.vertices = malloc(bytes);
    if (!test_check(generated.cpu.vertices != NULL, "allocate marker frame scratch"))
        return;
    memcpy(generated.cpu.vertices, part->cpu.vertices, bytes);
    for (size_t i = 0; i < generated.cpu.vertex_count; i++)
        generated.cpu.vertices[i].tangent = (mesh_tangent_t){0};
    gltf_status_t status = gltf_complete_frame(&generated, false, true);
    if (test_check(status == GLTF_OK, "generate marker frames from UVs")) {
        for (size_t i = 0; i < generated.cpu.vertex_count; i++) {
            float authored = part->cpu.vertices[i].tangent.w;
            test_check(authored == 1 && generated.cpu.vertices[i].tangent.w == authored,
                       "generated marker handedness matches Blender");
        }
    }
    free(generated.cpu.vertices);
}

static void test_gltf_layers(void)
{
    static const uint8_t triangle[] =
        "{\"asset\":{\"version\":\"2.0\"},\"nodes\":[{\"mesh\":0}],"
        "\"extensionsUsed\":[\"KHR_materials_clearcoat\",\"KHR_materials_transmission\"],"
        "\"extensionsRequired\":[\"KHR_materials_clearcoat\",\"KHR_materials_transmission\"],"
        "\"materials\":[{\"pbrMetallicRoughness\":{\"metallicFactor\":0},\"extensions\":{"
        "\"KHR_materials_clearcoat\":{\"clearcoatFactor\":0.75,\"clearcoatRoughnessFactor\":0.25},"
        "\"KHR_materials_transmission\":{\"transmissionFactor\":0.5}}}],"
        "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0},\"material\":0}]}],"
        "\"accessors\":[{\"bufferView\":0,\"type\":\"VEC3\",\"componentType\":5126,\"count\":3,"
        "\"min\":[0,0,0],\"max\":[1,1,0]}],"
        "\"buffers\":[{\"byteLength\":36,\"uri\":\"data:application/octet-stream;base64,"
        "AAAAAAAAAAAAAAAAAACAPwAAAAAAAAAAAAAAAAAAgD8AAAAA\"}],"
        "\"bufferViews\":[{\"buffer\":0,\"byteLength\":36}]}";
    gltf_asset_t *asset = NULL;
    gltf_status_t status = gltf_asset_create_memory(&asset, triangle, sizeof(triangle) - 1);
    const gltf_mesh_t *mesh = gltf_asset_mesh(asset, 0);
    test_check(status == GLTF_OK && mesh && mesh->material.clearcoat == 0.75f &&
               mesh->material.clearcoat_roughness == 0.25f && mesh->material.transmission == 0.5f &&
               mesh->material.blend == SCENE_OPAQUE, "scalar PBR layers preserve opaque coverage");
    gltf_asset_destroy(asset);
}

static void test_gltf_occlusion_without_index(void)
{
    static const struct {
        const char *path;
        const char *label;
    } cases[] = {
        {NN3D_TEST_ROOT "/assets/gltf/occlusion-no-index.gltf",
         "missing occlusion index permits out-of-range strength"},
        {NN3D_TEST_ROOT "/assets/gltf/occlusion-no-maps.gltf",
         "missing occlusion and metallic-roughness indices leave strength zero"}
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        gltf_asset_t *asset = NULL;
        gltf_status_t status = gltf_asset_create(&asset, cases[i].path);
        const gltf_mesh_t *mesh = gltf_asset_mesh(asset, 0);
        test_check(status == GLTF_OK && mesh && mesh->material.occlusion_strength == 0,
                   cases[i].label);
        gltf_asset_destroy(asset);
    }
}

static void test_gltf_budgets(void)
{
    cgltf_options options = {0};
    cgltf_data *data = NULL;
    cgltf_result result = cgltf_parse_file(&options, GLTF_TEST_PAIR, &data);
    if (!test_check(result == cgltf_result_success, "parse paired triangles"))
        return;
    gltf_status_t status = gltf_validate(data);
    if (!test_check(status == GLTF_OK, "validate paired triangles")) {
        cgltf_free(data);
        return;
    }
    result = cgltf_load_buffers(&options, data, GLTF_TEST_PAIR);
    if (test_check(result == cgltf_result_success, "load paired triangle buffers")) {
        size_t vertices = 3 * sizeof(mesh_vertex_t);
        size_t meshes = 2 * (vertices + 3 * sizeof(uint32_t));
        size_t image = 2 * 2 * TEXTURE_CHANNELS;
        test_gltf_mesh_budget(data, vertices - 1, GLTF_ERR_LIMIT);
        test_gltf_mesh_budget(data, meshes - 1, GLTF_ERR_LIMIT);
        test_gltf_mesh_budget(data, meshes, GLTF_OK);
        test_gltf_bad_material(data, meshes);
        test_gltf_layer_maps(data, meshes);
        test_gltf_occlusion(data, meshes);
        test_gltf_image_budget(data, image - 1, GLTF_ERR_LIMIT);
        test_gltf_image_budget(data, image, GLTF_OK);
        if (test_check(data->images_count == 1, "one source PNG")) {
            /* Borrow the same URI twice without changing the parser-owned array. */
            cgltf_image images[] = {data->images[0], data->images[0]};
            cgltf_data pair = { .images = images, .images_count = 2 };
            test_gltf_image_budget(&pair, 2 * image - 1, GLTF_ERR_LIMIT);
            test_gltf_image_budget(&pair, 2 * image, GLTF_OK);
        }
    }
    cgltf_free(data);
}

static void test_gltf_bad_material(cgltf_data *data, size_t bytes)
{
    if (!test_check(data->materials_count == 1, "one shared material"))
        return;
    cgltf_material *material = &data->materials[0];
    cgltf_material original = *material;
    material->pbr_metallic_roughness.metallic_factor = -1;
    test_gltf_mesh_budget(data, bytes, GLTF_ERR_FORMAT);
    *material = original;
    material->emissive_factor[0] = 2;
    test_gltf_mesh_budget(data, bytes, GLTF_ERR_FORMAT);
    *material = original;
    material->pbr_metallic_roughness.roughness_factor = 2;
    test_gltf_mesh_budget(data, bytes, GLTF_ERR_FORMAT);
    *material = original;
    material->clearcoat.clearcoat_factor = -1;
    test_gltf_mesh_budget(data, bytes, GLTF_ERR_FORMAT);
    *material = original;
    material->clearcoat.clearcoat_roughness_factor = INFINITY;
    test_gltf_mesh_budget(data, bytes, GLTF_ERR_FORMAT);
    *material = original;
    material->transmission.transmission_factor = 2;
    test_gltf_mesh_budget(data, bytes, GLTF_ERR_FORMAT);
    *material = original;
    material->normal_texture.scale = NAN;
    test_gltf_mesh_budget(data, bytes, GLTF_ERR_FORMAT);
    *material = original;
    material->pbr_metallic_roughness.metallic_roughness_texture.has_transform = true;
    test_gltf_mesh_budget(data, bytes, GLTF_ERR_UNSUPPORTED);
    *material = original;
    material->normal_texture.texcoord = 1;
    test_gltf_mesh_budget(data, bytes, GLTF_ERR_UNSUPPORTED);
    *material = original;
    /* Only the second primitive lacks UVs. Give it just the normal map. */
    cgltf_primitive *bare = &data->meshes[0].primitives[1];
    cgltf_material normal_only = {.normal_texture = original.normal_texture};
    bare->material = &normal_only;
    test_gltf_mesh_budget(data, bytes, GLTF_ERR_FORMAT);
    bare->material = NULL;
}

static void test_gltf_layer_maps(cgltf_data *data, size_t bytes)
{
    if (!test_check(data->materials_count == 1, "one material for layer tests"))
        return;
    cgltf_material *material = &data->materials[0];
    cgltf_material original = *material;
    cgltf_data copy = *data;
    char *required[] = {GLTF_CLEARCOAT, GLTF_TRANSMISSION};
    const cgltf_texture_view map = material->normal_texture;
    if (!test_check(map.texture != NULL, "source texture for layer maps"))
        return;
    const struct {
        cgltf_clearcoat coat;
        const char *label;
    } cases[] = {
        {{.clearcoat_texture = map}, "optional clearcoat weight map disables coat"},
        {{.clearcoat_roughness_texture = map}, "optional clearcoat roughness map disables coat"},
        {{.clearcoat_normal_texture = map}, "optional clearcoat normal map disables coat"}
    };
    copy.extensions_required = required;
    copy.extensions_required_count = 1;
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        material->clearcoat = cases[i].coat;
        material->clearcoat.clearcoat_factor = 1;
        test_gltf_mesh_budget(&copy, bytes, GLTF_ERR_UNSUPPORTED);
        test_gltf_optional_layers(data, bytes, cases[i].label);
    }
    material->clearcoat = original.clearcoat;
    material->transmission.transmission_factor = 1;
    material->transmission.transmission_texture = map;
    copy.extensions_required = required + 1;
    test_gltf_mesh_budget(&copy, bytes, GLTF_ERR_UNSUPPORTED);
    test_gltf_optional_layers(data, bytes, "optional transmission map disables transmission");
    material->clearcoat = (cgltf_clearcoat){.clearcoat_factor = 1, .clearcoat_texture = map};
    test_gltf_optional_layers(data, bytes, "optional mapped layers use base material");
    *material = original;
}

static void test_gltf_optional_layers(const cgltf_data *data, size_t bytes, const char *label)
{
    gltf_asset_t *asset = calloc(1, sizeof(*asset));
    if (!test_check(asset != NULL, "allocate textured layer test asset"))
        return;
    gltf_status_t status = gltf_read_meshes(asset, data, bytes);
    const gltf_mesh_t *mesh = gltf_asset_mesh(asset, 0);
    test_check(status == GLTF_OK && mesh && mesh->material.clearcoat == 0 &&
               mesh->material.transmission == 0, label);
    gltf_asset_destroy(asset);
}

static void test_gltf_occlusion(cgltf_data *data, size_t bytes)
{
    if (!test_check(data->materials_count == 1, "one material for occlusion tests"))
        return;
    cgltf_material *material = &data->materials[0];
    cgltf_material original = *material;
    cgltf_pbr_metallic_roughness *base = &material->pbr_metallic_roughness;
    cgltf_texture *color = base->base_color_texture.texture;
    if (!test_check(color && base->metallic_roughness_texture.texture,
                    "material has base color and packed data textures"))
        return;
    /* Two texture objects may share an image. Only the packed view supplies occlusion. */
    cgltf_texture packed = *base->metallic_roughness_texture.texture;
    base->metallic_roughness_texture.texture = &packed;
    for (size_t i = 0; i < sizeof(GLTF_OCCLUSION_CASES) / sizeof(GLTF_OCCLUSION_CASES[0]); i++) {
        const gltf_occlusion_case_t *test = &GLTF_OCCLUSION_CASES[i];
        material->occlusion_texture = (cgltf_texture_view){
            .texture = test->separate ? color : &packed,
            .scale = test->strength,
            .texcoord = test->texcoord,
            .has_transform = test->transformed
        };
        test_gltf_occlusion_case(data, bytes, test);
    }
    *material = original;
}

static void test_gltf_occlusion_case(const cgltf_data *data, size_t bytes,
                                     const gltf_occlusion_case_t *expected)
{
    gltf_asset_t *asset = calloc(1, sizeof(*asset));
    if (!test_check(asset != NULL, "allocate glTF occlusion test asset"))
        return;
    gltf_status_t status = gltf_read_meshes(asset, data, bytes);
    bool matches = status == expected->expected_status;
    if (matches && status == GLTF_OK) {
        const gltf_mesh_t *mesh = gltf_asset_mesh(asset, 0);
        matches = mesh && mesh->material.occlusion_strength == expected->expected_strength;
    }
    test_check(matches, expected->label);
    gltf_asset_destroy(asset);
}

static void test_gltf_mesh_budget(const cgltf_data *data, size_t bytes, gltf_status_t expected)
{
    gltf_asset_t *asset = calloc(1, sizeof(*asset));
    if (!test_check(asset != NULL, "allocate glTF mesh test asset"))
        return;
    gltf_status_t status = gltf_read_meshes(asset, data, bytes);
    test_check(status == expected, "mesh decoding respects material constraints and byte budget");
    gltf_asset_destroy(asset);
}

static void test_gltf_image_budget(const cgltf_data *data, size_t bytes, gltf_status_t expected)
{
    gltf_asset_t *asset = calloc(1, sizeof(*asset));
    if (!test_check(asset != NULL, "allocate glTF image test asset"))
        return;
    gltf_status_t status = gltf_read_images(asset, data, GLTF_TEST_PAIR, bytes);
    test_check(status == expected, "decoded RGBA byte budget");
    if (expected == GLTF_ERR_LIMIT && test_check(asset->images != NULL, "image slots")) {
        size_t last = data->images_count - 1;
        test_check(!asset->images[last].pixels, "no pixels for over-budget image");
        if (last > 0)
            test_check(asset->images[0].pixels != NULL, "first image fits before second fails");
    }
    gltf_asset_destroy(asset);
}

static void test_gltf_failures(const char *dir)
{
    size_t count = sizeof(GLTF_TEST_INVALID) / sizeof(GLTF_TEST_INVALID[0]);
    for (size_t i = 0; i < count; i++) {
        const gltf_test_case_t *item = &GLTF_TEST_INVALID[i];
        gltf_asset_t *asset = NULL;
        const uint8_t *bytes = (const uint8_t *)item->json;
        gltf_status_t status = gltf_asset_create_memory(&asset, bytes, strlen(item->json));
        test_check(status == item->status && !asset, item->label);
        gltf_asset_destroy(asset);
    }
    char path[PATH_BYTES] = {0};
    bool resolved = test_path(path, dir, "missing.gltf");
    if (!test_check(resolved, "resolve missing-buffer fixture path"))
        return;
    bool written = test_write_text(path, GLTF_TEST_MISSING);
    if (!test_check(written, "write missing-buffer fixture"))
        return;
    gltf_asset_t *asset = NULL;
    gltf_status_t status = gltf_asset_create(&asset, path);
    test_check(status == GLTF_ERR_FILE && !asset, "missing external buffer");
    gltf_asset_destroy(asset);
}

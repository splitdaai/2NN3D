#ifndef NN_WORLD_H
#define NN_WORLD_H

#include "nn3d/gltf.h"

enum {
    WORLD_VERSION = 1,
    WORLD_PATH_BYTES = 160,
    WORLD_JSON_BYTES = 64 * 1024
};

typedef enum {
    WORLD_OK = 0,
    WORLD_ERR_ARG,
    WORLD_ERR_SIZE,
    WORLD_ERR_JSON,
    WORLD_ERR_FIELD,
    WORLD_ERR_VERSION,
    WORLD_ERR_CAPACITY,
    WORLD_ERR_TRANSFORM,
    WORLD_ERR_PATH,
    WORLD_ERR_ASSET,
    WORLD_ERR_SCENE,
    WORLD_ERR_ALLOC
} world_status_t;

typedef struct {
    size_t offset; /* Byte offset into JSON, or zero during placement. */
    size_t line; /* One-based JSON line or zero without a document. */
    size_t column; /* One-based byte column or zero without a document. */
    size_t object; /* Object index, or NN_NONE for the enclosing document. */
    const char *message; /* Borrowed static string. */
} world_error_t;

typedef struct {
    char model[WORLD_PATH_BYTES]; /* Canonical asset-relative glTF or GLB path. */
    vec3_t position;
    quat_t rotation;
    vec3_t scale;
} world_object_t;

typedef struct {
    size_t count;
    world_object_t objects[SCENE_MAX_NODES];
} world_t;

typedef struct {
    const gltf_asset_t *asset;
    const gltf_gpu_t *gpu; /* Optional for headless placement. */
} world_model_t;

/* Borrow an already loaded model. Handles must outlive any placed nodes. */
typedef world_model_t (*world_resolve_fn)(void *user, const char *relative_path);

typedef struct {
    world_resolve_fn resolve;
    void *user;
} world_assets_t;

/* Read a bounded v1 JSON document. Failure leaves out unchanged. Error may be NULL. */
world_status_t world_read(world_t *out, world_error_t *error, const char *json, size_t bytes);

/* Resolve models and append transformed static glTF scenes. Failure leaves scene unchanged.
 * The caller owns uploaded models and updates the scene afterwards. Error may be NULL. */
world_status_t world_place(scene_t *scene, world_error_t *error, const world_t *world,
                           world_assets_t assets);

#endif /* NN_WORLD_H */

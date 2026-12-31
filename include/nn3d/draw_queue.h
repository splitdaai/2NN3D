#ifndef NN_DRAW_QUEUE_H
#define NN_DRAW_QUEUE_H

#include "nn3d/scene.h"

typedef enum {
    DRAW_OK = 0,
    DRAW_ERR_ARG
} draw_status_t;

/* The high bit selects the blended layer. Full program, texture and mesh names are retained.
 * Opaque textures group in order of first submission, independent of GL names.
 * Depth is signed along camera forward. Blended ties retain scene order across all states. */
typedef struct {
    uint64_t layer_program;
    uint64_t texture_mesh;
    float depth_m;
    uint32_t texture_order;
} draw_key_t;

typedef struct {
    draw_key_t key;
    size_t node;
    mesh_t mesh;
    mat4_t model; /* Presentation transform including wind, shared by colour and casters. */
    float radius_m; /* Posed local bound across all levels, also used for caster culling. */
    bool visible;
    bool caster;
} draw_entry_t;

/* Renderer-local history, never copied into a scene snapshot or simulation hash. */
typedef struct {
    uint64_t generation;
    uint32_t base_vao;
    size_t level; /* Mesh actually submitted after residency fallback. */
    size_t requested; /* Desired level. Service missing cache slots between frames. */
    bool screen_error;
    size_t finest;
    /* Store thresholds by value. The old borrowed descriptor may no longer exist. */
    float below_px[SCENE_MAX_LODS - 1];
} draw_history_t;

typedef struct {
    draw_entry_t entries[SCENE_MAX_NODES];
    draw_history_t history[SCENE_MAX_NODES];
    size_t skin_by_slot[SCENE_MAX_NODES]; /* Palette index plus one, or zero for bind pose. */
    size_t count;
    uintptr_t recording; /* Identity only. The queue retains no pointer to caller storage. */
} draw_queue_t;

/* Exact inputs for one rigid slot. Zero generation denotes a vacant or hidden slot.
 * Copy handle and material representations byte for byte. Padding changes can only miss. */
typedef struct {
    uint64_t generation;
    mat4_t world;
    unsigned char mesh[sizeof(mesh_t)];
    unsigned char texture[sizeof(texture_t)];
    unsigned char material[sizeof(scene_material_t)];
} draw_source_t;

/* Optional zero-initialized recording for one queue. The commands themselves remain
 * in the queue. Only successful rigid collections can reuse them. Keep both objects
 * in place and unmodified between calls. replays counts full command list hits. */
typedef struct {
    draw_source_t sources[SCENE_MAX_NODES];
    mat4_t clips[SCENE_MAX_NODES]; /* Indexed by node for each visible entry. */
    uintptr_t queue;
    size_t count;
    mat4_t view;
    mat4_t projection;
    int32_t height_px;
    uint32_t program;
    bool shadows;
    uint64_t replays;
} draw_commands_t;

/* A borrowed presentation-time palette. Every level must use the same skeleton. */
typedef struct {
    nn_ref_t node;
    const mat4_t *matrices;
    size_t count;
} draw_skin_t;

/* One actual opaque triangle in mesh-local coordinates and original index order.
 * Keep the mesh immutable. Recapture the face when replacing the mesh or its VAO.
 * Hidden, clipped, stale, animated and back-facing occluders are ignored. */
typedef struct {
    nn_ref_t node;
    uint32_t vao;
    vec3_t triangle[MESH_TRIANGLE_CORNERS];
} draw_occluder_t;

typedef struct {
    mat4_t view;
    mat4_t projection;
    int32_t height_px; /* Actual scene target in drawable pixels, independent of UI density. */
    uint32_t program;
    bool shadows;
    const draw_skin_t *skins; /* Optional, with one palette per animated node. */
    size_t skin_count;
    vec3_t wind_dir;
    float wind_strength_m;
    float wind_time_s;
    int32_t width_px; /* Required only for occlusion. */
    const draw_occluder_t *occluder; /* Optional. Never provide one for a clipped view. */
    draw_commands_t *commands; /* Optional. Skins, detail and occlusion bypass recording. */
} draw_view_t;

/* Copy a zero-based triangle from the CPU mesh used for this upload. Supply the original
 * index order. The CPU arrays may be released on return. Bind out->node with scene_capture_ref
 * after placing the mesh. Bad storage, ranges or selected positions leave out unchanged. */
draw_status_t draw_capture_occluder(draw_occluder_t *out, mesh_t mesh, const mesh_cpu_t *cpu,
                                    size_t triangle);

/* Exact major radius of a projected sphere in a perspective view with square pixels.
 * centre is in view space, looking down -Z. Returns infinity across the eye plane. */
float draw_radius_px(vec3_t centre, float radius_m, float focal_px);

/* A fresh level uses the nominal thresholds. Subsequent samples use a five-percent band.
 * Pass SCENE_MAX_LODS when there is no prior level. A NULL descriptor selects the base
 * mesh, as does a malformed level range. A cap also applies to an earlier, finer level.
 * Supply projected radius in pixels, or pixels per local metre in screen-error mode. */
size_t draw_level(const scene_detail_t *detail, size_t previous, float projected);

/* Predict nominal streamed detail for a borrowed node without touching draw history.
 * Use current wind for visibility, unbent bounds for screen error. Return SCENE_MAX_LODS
 * for an invalid, invisible or non-streamed node. Off-screen casters are excluded. */
size_t draw_preview_level(const scene_node_t *node, const draw_view_t *view);

/* Gather and sort one view into zero-initialized, reusable storage. The scene must remain
 * unchanged through submission. Off-camera casters stay in the list when shadows are on.
 * A node omitted from the queue starts at its nominal detail level on return.
 * No allocation. An invalid view, missing storage, malformed level range, stale or duplicate
 * skin reference, or a palette that does not match its mesh returns
 * DRAW_ERR_ARG. On failure an existing queue is empty. Its history belongs to that viewport. */
draw_status_t draw_collect(draw_queue_t *queue, const scene_t *scene, draw_view_t view);

#endif /* NN_DRAW_QUEUE_H */

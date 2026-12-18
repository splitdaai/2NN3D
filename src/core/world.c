/* Read bounded JSON placements and apply them to a scene with caller-owned assets. */
#include <assert.h>
#include <float.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "nn3d/world.h"

enum {
    WORLD_VERSION_CHAR = '0' + WORLD_VERSION,
    WORLD_TOP_FIELDS = 2,
    WORLD_Z = 2,
    WORLD_VEC_COMPONENTS = 3,
    WORLD_QUAT_COMPONENTS = 4,
    WORLD_NUMBER_BYTES = 96,
    WORLD_EXP_LIMIT = 1000
};

typedef enum {
    WORLD_FIELD_MODEL = 0,
    WORLD_FIELD_POSITION,
    WORLD_FIELD_ROTATION,
    WORLD_FIELD_SCALE,
    WORLD_FIELDS
} world_field_t;

typedef struct {
    bool version;
    bool objects;
} world_keys_t;

static const double WORLD_NUMBER_RADIX = 10;
static const char WORLD_PATH_ERROR[] = "model must be a relative glTF or GLB path";

typedef struct {
    const char *json;
    size_t length;
    size_t offset;
    size_t object;
    world_error_t *error;
} world_reader_t;

/* Record a diagnostic for the current reader position. */
static world_status_t world_fail(world_reader_t *reader, world_status_t status,
                                 const char *message);
/* Read the top-level fields and reject trailing input. */
static world_status_t world_document(world_reader_t *reader, world_t *out);
/* Read one top-level key and reject unknown or duplicate keys. */
static world_status_t world_document_field(world_reader_t *reader, world_t *out,
                                           world_keys_t *keys);
/* Read placements in order up to the scene capacity. */
static world_status_t world_objects(world_reader_t *reader, world_t *out);
/* Read a single object, supplying default rotation and scale. */
static world_status_t world_object(world_reader_t *reader, world_object_t *out);
/* Read one property and reject unknown or duplicate fields. */
static world_status_t world_field(world_reader_t *reader, world_object_t *out, uint32_t *fields);
/* Store a parsed transform component and check scale and rotation constraints. */
static world_status_t world_set_field(world_reader_t *reader, world_object_t *out,
                                      size_t field, const float values[WORLD_QUAT_COMPONENTS]);
/* Read a JSON property name and consume its colon. */
static bool world_key(world_reader_t *reader, char *key, size_t capacity);
/* Read exactly count numbers in a JSON array. */
static bool world_vector(world_reader_t *reader, float *out, size_t count);
/* Read a finite number using JSON grammar independently of the locale. */
static bool world_number(world_reader_t *reader, float *out);
/* Consume digits and accumulate up to the finite document budget. */
static size_t world_digits(world_reader_t *reader, double *value);
/* Read a signed exponent, allowing arbitrarily many leading zeroes. */
static bool world_exponent(world_reader_t *reader, double *out);
/* Read a bounded, unescaped printable ASCII string. */
static bool world_string(world_reader_t *reader, char *out, size_t capacity);
/* Return the next byte or NUL at the end of input. */
static char world_peek(const world_reader_t *reader);
/* Accept and consume an exact next byte. */
static bool world_take(world_reader_t *reader, char value);
/* Skip JSON's four whitespace characters. */
static void world_space(world_reader_t *reader);
/* Parse a closing delimiter or require a comma before the next member. */
static bool world_next(world_reader_t *reader, char close, bool *finished);
/* Accept asset-relative canonical paths with a supported extension. */
static bool world_is_path(const char *path);
/* Accept characters that can occur within one asset path segment. */
static bool world_is_path_char(char value);
/* Check positive scale and finite transform values, and normalize rotation. */
static bool world_normalize_transform(world_object_t *object);
/* Add one resolved glTF scene beneath its placement node. */
static world_status_t world_add(scene_t *scene, world_object_t object, world_assets_t assets);

world_status_t world_read(world_t *out, world_error_t *error, const char *json, size_t bytes)
{
    world_reader_t reader = {.json = json, .length = bytes, .object = NN_NONE, .error = error};
    if (error)
        *error = (world_error_t){.object = NN_NONE};
    if (!out || !json)
        return world_fail(&reader, WORLD_ERR_ARG, "expected an output and a JSON buffer");
    if (bytes > WORLD_JSON_BYTES)
        return world_fail(&reader, WORLD_ERR_SIZE, "world JSON exceeds the byte limit");
    world_t *result = calloc(1, sizeof(*result));
    if (!result)
        return world_fail(&reader, WORLD_ERR_ALLOC, "could not allocate the parsed world");
    world_status_t status = world_document(&reader, result);
    if (status == WORLD_OK)
        *out = *result;
    free(result);
    return status;
}

world_status_t world_place(scene_t *scene, world_error_t *error, const world_t *world,
                           world_assets_t assets)
{
    world_reader_t reader = {.object = NN_NONE, .error = error};
    if (error)
        *error = (world_error_t){.object = NN_NONE};
    if (!scene || !world || !assets.resolve)
        return world_fail(&reader, WORLD_ERR_ARG, "expected scene, world and asset resolver");
    if (world->count > SCENE_MAX_NODES)
        return world_fail(&reader, WORLD_ERR_CAPACITY, "world exceeds scene capacity");
    scene_t *result = malloc(sizeof(*result));
    if (!result)
        return world_fail(&reader, WORLD_ERR_ALLOC, "could not allocate the staged scene");
    memcpy(result, scene, sizeof(*result));
    world_status_t status = WORLD_OK;
    for (size_t i = 0; i < world->count && status == WORLD_OK; i++) {
        reader.object = i;
        status = world_add(result, world->objects[i], assets);
    }
    if (status == WORLD_OK)
        memcpy(scene, result, sizeof(*scene));
    free(result);
    if (status == WORLD_ERR_PATH)
        return world_fail(&reader, status, WORLD_PATH_ERROR);
    if (status == WORLD_ERR_ASSET)
        return world_fail(&reader, status, "could not resolve or place the static glTF model");
    if (status == WORLD_ERR_CAPACITY)
        return world_fail(&reader, status, "not enough scene slots for the model");
    if (status == WORLD_ERR_TRANSFORM)
        return world_fail(&reader, status, "invalid placement transform");
    if (status != WORLD_OK)
        return world_fail(&reader, status, "could not add or transform the placement node");
    return WORLD_OK;
}

static world_status_t world_fail(world_reader_t *reader, world_status_t status,
                                 const char *message)
{
    assert(reader && message);
    world_error_t *error = reader->error;
    if (!error)
        return status;
    *error = (world_error_t){
        .offset = reader->offset, .object = reader->object, .message = message
    };
    if (reader->json) {
        assert(reader->offset <= reader->length);
        error->line = 1;
        error->column = 1;
        for (size_t i = 0; i < reader->offset; i++) {
            if (reader->json[i] == '\n') {
                error->line++;
                error->column = 1;
            } else {
                error->column++;
            }
        }
    }
    return status;
}

static world_status_t world_document(world_reader_t *reader, world_t *out)
{
    world_space(reader);
    if (!world_take(reader, '{'))
        return world_fail(reader, WORLD_ERR_JSON, "expected a world object");
    world_keys_t keys = {0};
    bool finished = false;
    for (size_t i = 0; i < WORLD_TOP_FIELDS && !finished; i++) {
        world_status_t status = world_document_field(reader, out, &keys);
        if (status != WORLD_OK)
            return status;
        if (!world_next(reader, '}', &finished))
            return world_fail(reader, WORLD_ERR_JSON, "expected a comma or closing brace");
    }
    if (!finished)
        return world_fail(reader, WORLD_ERR_FIELD, "unknown or repeated world property");
    if (!keys.version || !keys.objects)
        return world_fail(reader, WORLD_ERR_FIELD, "world requires version and objects");
    world_space(reader);
    if (reader->offset != reader->length)
        return world_fail(reader, WORLD_ERR_JSON, "unexpected data after the world object");
    return WORLD_OK;
}

static world_status_t world_document_field(world_reader_t *reader, world_t *out,
                                           world_keys_t *keys)
{
    char key[WORLD_PATH_BYTES] = {0};
    if (!world_key(reader, key, sizeof(key)))
        return world_fail(reader, WORLD_ERR_JSON, "expected a world property");
    if (!keys->version && strcmp(key, "version") == 0) {
        world_space(reader);
        size_t offset = reader->offset;
        float ignored = 0;
        if (!world_number(reader, &ignored) || reader->offset != offset + 1 ||
            reader->json[offset] != WORLD_VERSION_CHAR)
            return world_fail(reader, WORLD_ERR_VERSION, "expected world schema version 1");
        keys->version = true;
        return WORLD_OK;
    }
    if (!keys->objects && strcmp(key, "objects") == 0) {
        keys->objects = true;
        return world_objects(reader, out);
    }
    return world_fail(reader, WORLD_ERR_FIELD, "unknown or repeated world property");
}

static world_status_t world_objects(world_reader_t *reader, world_t *out)
{
    world_space(reader);
    if (!world_take(reader, '['))
        return world_fail(reader, WORLD_ERR_JSON, "expected an array of placements");
    world_space(reader);
    if (world_take(reader, ']'))
        return WORLD_OK;
    bool finished = false;
    for (size_t i = 0; i < SCENE_MAX_NODES && !finished; i++) {
        reader->object = i;
        world_status_t status = world_object(reader, &out->objects[i]);
        if (status != WORLD_OK)
            return status;
        out->count++;
        if (!world_next(reader, ']', &finished))
            return world_fail(reader, WORLD_ERR_JSON, "expected a comma or closing bracket");
    }
    if (!finished) {
        reader->object = out->count;
        return world_fail(reader, WORLD_ERR_CAPACITY, "too many world objects");
    }
    reader->object = NN_NONE;
    return WORLD_OK;
}

static world_status_t world_object(world_reader_t *reader, world_object_t *out)
{
    world_space(reader);
    if (!world_take(reader, '{'))
        return world_fail(reader, WORLD_ERR_JSON, "expected a placement object");
    out->rotation = quat_identity();
    out->scale = vec_make(1, 1, 1);
    uint32_t fields = 0;
    bool finished = false;
    for (size_t i = 0; i < WORLD_FIELDS && !finished; i++) {
        world_status_t status = world_field(reader, out, &fields);
        if (status != WORLD_OK)
            return status;
        if (!world_next(reader, '}', &finished))
            return world_fail(reader, WORLD_ERR_JSON, "expected a comma or closing brace");
    }
    if (!finished)
        return world_fail(reader, WORLD_ERR_FIELD, "unknown or repeated placement property");
    const uint32_t required = (1u << WORLD_FIELD_MODEL) | (1u << WORLD_FIELD_POSITION);
    if ((fields & required) != required)
        return world_fail(reader, WORLD_ERR_FIELD, "placement requires model and position");
    return WORLD_OK;
}

static world_status_t world_field(world_reader_t *reader, world_object_t *out, uint32_t *fields)
{
    static const char *const names[WORLD_FIELDS] = {
        [WORLD_FIELD_MODEL] = "model",
        [WORLD_FIELD_POSITION] = "position",
        [WORLD_FIELD_ROTATION] = "rotation",
        [WORLD_FIELD_SCALE] = "scale"
    };
    static const char *const vector_errors[WORLD_FIELDS] = {
        [WORLD_FIELD_POSITION] = "expected position with three finite components",
        [WORLD_FIELD_ROTATION] = "expected rotation with four finite components",
        [WORLD_FIELD_SCALE] = "expected scale with three finite components"
    };
    char key[WORLD_PATH_BYTES] = {0};
    if (!world_key(reader, key, sizeof(key)))
        return world_fail(reader, WORLD_ERR_JSON, "expected a placement property");
    size_t field = 0;
    while (field < WORLD_FIELDS && strcmp(names[field], key) != 0)
        field++;
    if (field == WORLD_FIELDS || (*fields & (1u << field)) != 0)
        return world_fail(reader, WORLD_ERR_FIELD, "unknown or repeated placement property");
    *fields |= 1u << field;
    world_space(reader);
    if (field == WORLD_FIELD_MODEL) {
        if (!world_string(reader, out->model, sizeof(out->model)) || !world_is_path(out->model))
            return world_fail(reader, WORLD_ERR_PATH, WORLD_PATH_ERROR);
        return WORLD_OK;
    }
    float values[WORLD_QUAT_COMPONENTS] = {0};
    size_t count = field == WORLD_FIELD_ROTATION ? WORLD_QUAT_COMPONENTS : WORLD_VEC_COMPONENTS;
    if (!world_vector(reader, values, count))
        return world_fail(reader, WORLD_ERR_TRANSFORM, vector_errors[field]);
    return world_set_field(reader, out, field, values);
}

static world_status_t world_set_field(world_reader_t *reader, world_object_t *out,
                                      size_t field, const float values[WORLD_QUAT_COMPONENTS])
{
    assert(reader && out && values);
    assert(field > WORLD_FIELD_MODEL && field < WORLD_FIELDS);
    vec3_t xyz = vec_make(values[0], values[1], values[WORLD_Z]);
    if (field == WORLD_FIELD_POSITION) {
        out->position = xyz;
    } else if (field == WORLD_FIELD_ROTATION) {
        quat_t rotation = {.imaginary = xyz, .w = values[WORLD_VEC_COMPONENTS]};
        if (quat_normalize(&out->rotation, rotation) != QUAT_OK)
            return world_fail(reader, WORLD_ERR_TRANSFORM, "rotation must be a nonzero quaternion");
    } else {
        if (xyz.x <= 0 || xyz.y <= 0 || xyz.z <= 0)
            return world_fail(reader, WORLD_ERR_TRANSFORM, "scale must be positive on every axis");
        out->scale = xyz;
    }
    return WORLD_OK;
}

static bool world_key(world_reader_t *reader, char *key, size_t capacity)
{
    assert(reader && key && capacity > 0);
    world_space(reader);
    return world_string(reader, key, capacity) && world_take(reader, ':');
}

static bool world_vector(world_reader_t *reader, float *out, size_t count)
{
    if (!world_take(reader, '['))
        return false;
    for (size_t i = 0; i < count; i++) {
        if (i != 0 && !world_take(reader, ','))
            return false;
        if (!world_number(reader, &out[i]))
            return false;
        world_space(reader);
    }
    return world_take(reader, ']');
}

static bool world_number(world_reader_t *reader, float *out)
{
    world_space(reader);
    size_t start = reader->offset;
    bool negative = world_take(reader, '-');
    double value = 0;
    if (!world_take(reader, '0') && world_digits(reader, &value) == 0)
        return false;
    double power = 0;
    if (world_take(reader, '.')) {
        size_t digits = world_digits(reader, &value);
        if (digits == 0)
            return false;
        power = -(double)digits;
    }
    if (!world_exponent(reader, &power) || reader->offset - start > WORLD_NUMBER_BYTES)
        return false;
    if (value != 0)
        value *= pow(WORLD_NUMBER_RADIX, power);
    if (!isfinite(value) || value > FLT_MAX)
        return false;
    *out = (float)(negative ? -value : value);
    return true;
}

static size_t world_digits(world_reader_t *reader, double *value)
{
    assert(reader && value && reader->offset <= reader->length);
    size_t start = reader->offset;
    char c = world_peek(reader);
    while (c >= '0' && c <= '9') {
        *value = *value * WORLD_NUMBER_RADIX + (double)(c - '0');
        reader->offset++;
        c = world_peek(reader);
    }
    return reader->offset - start;
}

static bool world_exponent(world_reader_t *reader, double *out)
{
    assert(reader && out && reader->offset <= reader->length);
    if (!world_take(reader, 'e') && !world_take(reader, 'E'))
        return true;
    bool negative = world_take(reader, '-');
    if (!negative)
        (void)world_take(reader, '+');
    double value = 0;
    if (world_digits(reader, &value) == 0)
        return false;
    value = fmin(value, WORLD_EXP_LIMIT);
    *out += negative ? -value : value;
    return true;
}

static bool world_string(world_reader_t *reader, char *out, size_t capacity)
{
    assert(reader && out && capacity > 0 && reader->offset <= reader->length);
    if (!world_take(reader, '"'))
        return false;
    size_t length = 0;
    const char printable_first = ' ';
    const char printable_last = '~';
    char c = world_peek(reader);
    while (c != '"') {
        if (c < printable_first || c > printable_last || c == '\\' || length + 1 >= capacity)
            return false;
        out[length++] = c;
        reader->offset++;
        c = world_peek(reader);
    }
    out[length] = '\0';
    reader->offset++;
    world_space(reader);
    return true;
}

static char world_peek(const world_reader_t *reader)
{
    return reader->offset < reader->length ? reader->json[reader->offset] : '\0';
}

static bool world_take(world_reader_t *reader, char value)
{
    assert(reader && value != '\0' && reader->offset <= reader->length);
    if (world_peek(reader) != value)
        return false;
    reader->offset++;
    return true;
}

static void world_space(world_reader_t *reader)
{
    assert(reader && reader->offset <= reader->length);
    char c = world_peek(reader);
    while (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
        reader->offset++;
        c = world_peek(reader);
    }
}

static bool world_next(world_reader_t *reader, char close, bool *finished)
{
    assert(reader && finished && reader->offset <= reader->length);
    world_space(reader);
    *finished = world_take(reader, close);
    return *finished || world_take(reader, ',');
}

static bool world_is_path(const char *path)
{
    size_t segment = 0;
    for (size_t i = 0; i < WORLD_PATH_BYTES; i++) {
        char c = path[i];
        if (c == '\0') {
            const char *ext = strrchr(path + segment, '.');
            return ext && (strcmp(ext, ".glb") == 0 || strcmp(ext, ".gltf") == 0);
        }
        if (i == segment && (c == '.' || c == '/'))
            return false;
        if (c == '/')
            segment = i + 1;
        else if (!world_is_path_char(c))
            return false;
    }
    return false;
}

static bool world_is_path_char(char value)
{
    return (value >= '0' && value <= '9') || (value >= 'A' && value <= 'Z') ||
           (value >= 'a' && value <= 'z') || value == '-' || value == '_' || value == '.';
}

static bool world_normalize_transform(world_object_t *object)
{
    assert(object);
    vec3_t p = object->position;
    vec3_t s = object->scale;
    return isfinite(p.x) && isfinite(p.y) && isfinite(p.z) &&
           isfinite(s.x) && isfinite(s.y) && isfinite(s.z) && s.x > 0 && s.y > 0 && s.z > 0 &&
           quat_normalize(&object->rotation, object->rotation) == QUAT_OK;
}

static world_status_t world_add(scene_t *scene, world_object_t object, world_assets_t assets)
{
    assert(scene && scene->count <= SCENE_MAX_NODES && assets.resolve);
    if (!world_is_path(object.model))
        return WORLD_ERR_PATH;
    if (!world_normalize_transform(&object))
        return WORLD_ERR_TRANSFORM;
    world_model_t model = assets.resolve(assets.user, object.model);
    if (!model.asset || gltf_asset_skeleton(model.asset).count != 0)
        return WORLD_ERR_ASSET;
    size_t node = NN_NONE;
    scene_status_t added = scene_add(scene, &node, NN_NONE);
    if (added != SCENE_OK)
        return added == SCENE_ERR_FULL ? WORLD_ERR_CAPACITY : WORLD_ERR_SCENE;
    if (scene_set_position(scene, node, object.position) != SCENE_OK ||
        scene_set_rotation(scene, node, object.rotation) != SCENE_OK ||
        scene_set_scale(scene, node, object.scale) != SCENE_OK)
        return WORLD_ERR_SCENE;
    size_t needed = 0;
    gltf_placement_t placement = {.parent = node, .gpu = model.gpu};
    gltf_status_t status = gltf_scene_add(scene, &needed, model.asset, placement);
    if (status != GLTF_OK)
        return status == GLTF_ERR_CAPACITY ? WORLD_ERR_CAPACITY : WORLD_ERR_ASSET;
    return WORLD_OK;
}

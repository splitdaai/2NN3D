/* Same vertex attributes and samplers on desktop GL and WebGL 2. */

#include "glsl.h"
#include "glsl_shadow.h"

/* The direct light is constant across a verified flat triangle. Keep the same
 * equations in both stages and evaluate depth-dependent fog per fragment. */
#define INSTANCE_SUN \
    "uniform vec3 u_tint;\n" \
    "uniform vec3 u_light_dir;\n" \
    "uniform vec3 u_sun;\n" \
    "uniform float u_ambient;\n"
#define INSTANCE_DIRECT \
    "    vec3 travel = u_light_dir / max(length(u_light_dir), 1e-20);\n" \
    "    float direct = max(dot(normalize(v_normal), -travel), 0.0);\n"
#define INSTANCE_LIT "    vec3 lit = albedo * (vec3(u_ambient) + u_sun * direct);\n"

#define FACE_PREFIX "#define NN_FACE_LIGHT\n"
const char GLSL_INSTANCE_FACE_VERT[] =
    FACE_PREFIX
    /* Spectral weights sum to one, preserving the CPU wind displacement bound.
     * Time is supplied by the caller, including the choice of playback speed. */
    "const vec2 WIND_SPATIAL_A_RAD_M = vec2(1.7, 0.8);\n"
    "const vec2 WIND_SPATIAL_B_RAD_M = vec2(0.9, -2.1);\n"
    "const vec2 WIND_SPEED_RAD_S = vec2(2.2, 3.7);\n"
    "const vec2 WIND_WEIGHTS = vec2(0.65, 0.35);\n"
    "const float FADE_START = 0.8;\n"
    "const float NORMAL_UP_BIAS = 2.5;\n"
    "const float CLIP_HALF = 0.5;\n"
    "in vec3 a_position;\n"
    "in vec3 a_normal;\n"
    "in vec4 a_tangent;\n"
    "in vec2 a_uv;\n"
    /* Attribute locations match INSTANCE_ROOT and INSTANCE_SCALE in render_instances.c. */
    "layout(location = 6) in vec4 a_root_yaw;\n"
    "layout(location = 7) in vec4 a_scale_tint;\n"
    "uniform mat4 u_view_proj;\n"
    "uniform mat4 u_shadow_clip;\n"
    "uniform vec3 u_eye;\n"
    "uniform vec3 u_wind;\n"
    "uniform float u_time;\n"
    "uniform float u_distance;\n"
    "uniform bool u_grass;\n"
    "#ifdef NN_FACE_LIGHT\n"
    INSTANCE_SUN
    "#endif\n"
    "out vec3 v_normal;\n"
    "out vec3 v_world;\n"
    "out vec4 v_tangent;\n"
    "out vec2 v_uv;\n"
    "out vec3 v_shadow;\n"
    "flat out vec3 v_tint;\n"
    "void main()\n"
    "{\n"
    "    vec3 root = a_root_yaw.xyz;\n"
    "    float yaw = a_root_yaw.w;\n"
    "    float c = cos(yaw);\n"
    "    float s = sin(yaw);\n"
    "    mat2 turn = mat2(c, -s, s, c);\n"
    "    float scale = a_scale_tint.x;\n"
    "    if (u_distance > 0.0)\n"
    "        scale *= 1.0 - smoothstep(FADE_START, 1.0, length(root - u_eye) / u_distance);\n"
    "    vec3 p = a_position;\n"
    "    p.xz = turn * p.xz;\n"
    "    v_normal = a_normal;\n"
    "    v_normal.xz = turn * v_normal.xz;\n"
    "    if (u_grass) {\n"
    "        float h = clamp(p.y, 0.0, 1.0);\n"
    "        vec2 phase = vec2(dot(root.xz, WIND_SPATIAL_A_RAD_M),\n"
    "                          dot(root.xz, WIND_SPATIAL_B_RAD_M));\n"
    "        float wave = dot(WIND_WEIGHTS, sin(phase + u_time * WIND_SPEED_RAD_S));\n"
    "        p += u_wind * (h * h * wave);\n"
    "        v_normal = normalize(v_normal + vec3(0.0, NORMAL_UP_BIAS, 0.0));\n"
    "    }\n"
    "    vec4 world = vec4(root + p * scale, 1.0);\n"
    "    gl_Position = u_view_proj * world;\n"
    "    v_world = world.xyz;\n"
    "    v_tangent = a_tangent;\n"
    "    v_tangent.xz = turn * a_tangent.xz;\n"
    "    v_shadow = (u_shadow_clip * world).xyz * CLIP_HALF + CLIP_HALF;\n"
    "#ifdef NN_FACE_LIGHT\n"
    INSTANCE_DIRECT
    "    vec3 albedo = a_scale_tint.yzw * u_tint;\n"
    INSTANCE_LIT
    "    v_tint = lit;\n"
    "#else\n"
    "    v_tint = a_scale_tint.yzw;\n"
    "#endif\n"
    "    v_uv = a_uv;\n"
    "}\n";

const char *const GLSL_INSTANCE_VERT = GLSL_INSTANCE_FACE_VERT + sizeof(FACE_PREFIX) - 1;

const char GLSL_INSTANCE_FRAG[] =
    "const float DIFFUSE_WRAP = 0.5;\n"
    "in vec3 v_normal;\n"
    "in vec3 v_world;\n"
    "uniform vec4 u_clip_plane;\n"
    "in vec2 v_uv;\n"
    "in vec3 v_shadow;\n"
    "flat in vec3 v_tint;\n"
    "uniform highp sampler2D u_albedo;\n"
    "uniform vec3 u_tint;\n"
    "uniform vec3 u_light_dir;\n"
    "uniform vec3 u_sun;\n"
    "uniform float u_ambient;\n"
    "uniform float u_cutoff;\n"
    "uniform bool u_grass;\n"
    "uniform bool u_coverage;\n"
    "uniform vec3 u_fog_color;\n"
    "uniform float u_fog_density;\n"
    "out vec4 f_color;\n"
    GLSL_DAYLIGHT
    GLSL_SHADOW_TEST
    "void main()\n"
    "{\n"
    "    vec4 texel = texture(u_albedo, v_uv);\n"
    "    vec2 gradient = shadow_gradient();\n"
    "    if (dot(vec4(v_world, 1.0), u_clip_plane) < 0.0) discard;\n"
    "    if (texel.a < u_cutoff) discard;\n"
    "    vec3 travel = u_light_dir / max(length(u_light_dir), 1e-20);\n"
    "    vec3 normal = normalize(v_normal);\n"
    "    float d = dot(normal, -travel);\n"
    "    float wrapped = (d + DIFFUSE_WRAP) / (1.0 + DIFFUSE_WRAP);\n"
    "    float direct = max(u_grass ? wrapped : d, 0.0);\n"
    "    int layer = 0;\n"
    "    direct *= shadow_attenuation(gradient, layer);\n"
    "    vec3 albedo = shadow_tint(texel.rgb * v_tint * u_tint, layer);\n"
    "    vec3 lit = albedo * (ambient_light(normal) + u_sun * direct);\n"
    "    f_color = vec4(fog_surface(lit), u_coverage ? texel.a : 1.0);\n"
    "}\n";

/* The WebGL opaque path has no clipping, cutouts, daylight or shadow map. Keep
 * the same diffuse and fog equations without discard or unused interpolation. */
#define INSTANCE_OUTPUT \
    "uniform vec3 u_fog_color;\n" \
    "uniform float u_fog_density;\n" \
    "out vec4 f_color;\n" \
    "void main()\n" \
    "{\n"

#define INSTANCE_LIGHT INSTANCE_SUN INSTANCE_OUTPUT INSTANCE_DIRECT

#define INSTANCE_FINISH \
    "    if (u_fog_density > 0.0)\n" \
    "        lit = mix(u_fog_color, lit, exp(-u_fog_density / gl_FragCoord.w));\n" \
    "    f_color = vec4(lit, 1.0);\n" \
    "}\n"

const char GLSL_INSTANCE_SOLID_FRAG[] =
    "in vec3 v_normal;\n"
    "in vec2 v_uv;\n"
    "flat in vec3 v_tint;\n"
    "uniform highp sampler2D u_albedo;\n"
    INSTANCE_LIGHT
    "    vec3 albedo = texture(u_albedo, v_uv).rgb * v_tint * u_tint;\n"
    INSTANCE_LIT
    INSTANCE_FINISH;

/* A verified white texel contributes exactly one in every channel. */
const char GLSL_INSTANCE_PLAIN_FRAG[] =
    "in vec3 v_normal;\n"
    "flat in vec3 v_tint;\n"
    INSTANCE_LIGHT
    "    vec3 albedo = v_tint * u_tint;\n"
    INSTANCE_LIT
    INSTANCE_FINISH;

const char GLSL_INSTANCE_FACE_FRAG[] =
    "flat in vec3 v_tint;\n"
    INSTANCE_OUTPUT
    "    vec3 lit = v_tint;\n"
    INSTANCE_FINISH;

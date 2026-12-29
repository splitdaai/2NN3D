/* glsl.c: owns the source text of the scene programs. */

#include "glsl.h"
#include "glsl_shadow.h"
#include "nn3d/indirect.h"
#include "nn3d/light.h"

#define GLSL_TEXT_IMPL(value) #value
#define GLSL_TEXT(value) GLSL_TEXT_IMPL(value)
#define GLSL_LOCAL_PREFIX "#define LOCAL_LIGHTS " GLSL_TEXT(LIGHTS_PER_DRAW) "\n"
#define GLSL_MASK_PREFIX "#define MESH_DISCARD\n"

/* The renderer substitutes the queried palette capacity for the array bound.
 * Attribute locations are shared with the separate stream in mesh_gpu.c. */
#define GLSL_SKIN                                                                 \
    "layout(location=4) in vec4 a_joints;\n"                                     \
    "layout(location=5) in vec4 a_weights;\n"                                    \
    "uniform bool u_skinned;\n"                                                 \
    "uniform mat4 u_skin[%zu];\n"                                                \
    "mat4 skin_matrix() {\n"                                                    \
    "    ivec4 j = ivec4(a_joints);\n"                                          \
    "    return u_skin[j.x] * a_weights.x + u_skin[j.y] * a_weights.y +\n"        \
    "           u_skin[j.z] * a_weights.z + u_skin[j.w] * a_weights.w;\n"          \
    "}\n"

const char GLSL_MESH_VERT[] =
    GLSL_SKIN
    "in vec3 a_position;\n"
    /* Singular blended transforms have no inverse. Keep the original normal. */
    "const float SKIN_MIN_DETERMINANT = 1e-8;\n"
    "in vec3 a_normal;\n"
    "in vec2 a_uv;\n"
    "in vec4 a_tangent;\n"
    "uniform mat4 u_model;\n"
    "out vec3 v_world;\n"
#ifndef NN3D_NO_INSTANCES
    /* INSTANCE_SCALE carries (unit scale, RGB) on an assembled scene mesh. */
    "layout(location=7) in vec4 a_part;\n"
#endif
    "flat out vec3 v_tint;\n"
    "out vec4 v_tangent;\n"
    "uniform mat4 u_mvp;\n"
    "uniform mat4 u_shadow_clip;\n"
    "out vec3 v_shadow;\n"
    "uniform mat3 u_normal;\n"
    "out vec3 v_normal;\n"
    "out vec2 v_uv;\n"
    "void main()\n"
    "{\n"
    "    vec4 position = vec4(a_position, 1.0);\n"
    "    vec3 normal = a_normal;\n"
    "    mat3 tangent_basis = mat3(1.0);\n"
    "    if (u_skinned) {\n"
    "        mat4 skin = skin_matrix();\n"
    "        position = skin * position;\n"
    "        mat3 basis = mat3(skin);\n"
    "        if (abs(determinant(basis)) > SKIN_MIN_DETERMINANT) {\n"
    "            tangent_basis = basis;\n"
    "            normal = transpose(inverse(basis)) * normal;\n"
    "        }\n"
    "    }\n"
    "    v_shadow = (u_shadow_clip * position).xyz * 0.5 + 0.5;\n"
    "    v_normal = u_normal * normal;\n"
    "    v_world = (u_model * position).xyz;\n"
#ifdef NN3D_NO_INSTANCES
    "    v_tint = vec3(1.0);\n"
#else
    "    v_tint = a_part.yzw;\n"
#endif
    "    mat3 model = mat3(u_model) * tangent_basis;\n"
    "    float handedness = a_tangent.w * sign(determinant(model));\n"
    "    v_tangent = vec4(model * a_tangent.xyz, handedness);\n"
    "    v_uv = a_uv;\n"
    "    gl_Position = u_mvp * position;\n"
    "}\n";

const char GLSL_DAY_VERT[] =
    "void main() {\n"
    "    const vec2 p[3] = vec2[3](vec2(-1,-1), vec2(3,-1), vec2(-1,3));\n"
    "    gl_Position = vec4(p[gl_VertexID], 1.0, 1.0);\n"
    "}\n";

const char GLSL_DAY_FRAG[] =
    "uniform vec3 u_light_dir, u_sun;\n"
    GLSL_DAY_RADIANCE
    "out vec4 f_color;\n"
    "void main() {\n"
    "    vec3 ray = normalize(u_rays * vec3(gl_FragCoord.xy, 1.0));\n"
    "    f_color = vec4(sky_radiance(ray), 1.0);\n"
    "}\n";

const char GLSL_LOCAL_FRAG[] =
    GLSL_LOCAL_PREFIX
    GLSL_MASK_PREFIX
    "#ifdef LOCAL_LIGHTS\n"
    "const int rows = " GLSL_TEXT(GLSL_VECTORS_PER_LIGHT) ";\n"
    "const float minDistance = " GLSL_TEXT(LIGHT_MIN_DISTANCE_M) ";\n"
    "const float pointMarker = " GLSL_TEXT(GLSL_POINT_MARKER) ";\n"
    "uniform vec4 u_local[LOCAL_LIGHTS * rows];\n"
    "uniform int u_local_count;\n"
    "#endif\n"
    "in vec3 v_normal;\n"
    "in vec3 v_world;\n"
    "flat in vec3 v_tint;\n"
    "uniform vec3 u_response;\n"
    "uniform vec3 u_weights;\n"
    "uniform vec4 u_water;\n"
    "uniform float u_phase;\n"
    "uniform bool u_coverage;\n"
    "in vec4 v_tangent;\n"
    "uniform vec3 u_sky_ambient;\n"
    "uniform samplerCube u_reflection_probe;\n"
    "uniform float u_reflection_strength;\n"
    "uniform float u_reflection_intensity;\n"
    "uniform vec4 u_clip_plane;\n"
    "uniform highp sampler2D u_planar_map;\n"
    "uniform mat4 u_planar_clip;\n"
    "uniform float u_planar_strength;\n"
    "uniform float u_occlusion_strength;\n"
    "uniform bool u_ggx;\n"
    "uniform float u_metallic;\n"
    "uniform float u_roughness;\n"
    "uniform vec3 u_emissive;\n"
    "uniform highp sampler2D u_emissive_map;\n"
    "uniform bool u_has_emissive;\n"
    "uniform float u_normal_scale;\n"
    "uniform highp sampler2D u_packed_map;\n"
    "uniform highp sampler2D u_normal_map;\n"
    "uniform bool u_has_packed;\n"
    "uniform bool u_has_normal;\n"
    "in vec2 v_uv;\n"
    "in vec3 v_shadow;\n"
    "uniform sampler2D u_albedo;\n"
    "uniform float u_cutoff;\n"
    "uniform float u_opacity;\n"
    "uniform vec3 u_light_dir;\n"
    "uniform vec3 u_fog_color;\n"
    "uniform float u_fog_density;\n"
    "uniform vec3 u_tint;\n"
    "uniform float u_ambient;\n"
    "uniform vec3 u_sun;\n"
    GLSL_DAYLIGHT
    "out vec4 f_color;\n"
    GLSL_SHADOW_TEST
    /* The sun's units are normalized to a white Lambert receiver at normal incidence.
     * Multiply the BRDF by pi to preserve that convention. The two square roots in
     * visibility are the height-correlated Smith masking and shadowing terms. */
    "const float PI = 3.14159265;\n"
    "const float MIN_ROUGHNESS = 0.089;\n"
    "const float EPS = 1e-7;\n"
    /* XYZ strengths for baked diffuse, live diffuse and local reflection. W is the
     * number of populated proxies. The grid spans one spacing each side of its centre. */
    "uniform vec4 u_indirect;\n"
    "uniform vec4 u_indirect_grid;\n"
    "const int side = " GLSL_TEXT(INDIRECT_GRID_SIDE) ";\n"
    "const int channels = " GLSL_TEXT(INDIRECT_CHANNELS) ";\n"
    "const int sphere_rows = " GLSL_TEXT(GLSL_VECTORS_PER_SPHERE) ";\n"
    "const int max_spheres = " GLSL_TEXT(INDIRECT_MAX_SPHERES) ";\n"
    "uniform vec4 u_indirect_field[side * side * side * channels];\n"
    "uniform vec4 u_indirect_spheres[max_spheres * sphere_rows];\n"
    "vec3 baked_diffuse(vec3 n)\n"
    "{\n"
    "    vec3 offset = (v_world - u_indirect_grid.xyz) / u_indirect_grid.w;\n"
    "    float edge = max(abs(offset.x), max(abs(offset.y), abs(offset.z)));\n"
    "    if (edge >= 2.0) return vec3(0.0);\n"
    "    vec3 cell = clamp(offset + 1.0, 0.0, 2.0);\n"
    "    ivec3 lo = min(ivec3(cell), ivec3(side - 2));\n"
    "    vec3 f = cell - vec3(lo);\n"
    "    vec4 basis = vec4(1.0, n);\n"
    "    vec3 sum = vec3(0.0);\n"
    "    for (int i = 0; i < 8; ++i) {\n"
    "        ivec3 corner = ivec3(i & 1, (i >> 1) & 1, i >> 2);\n"
    "        vec3 w = mix(1.0 - f, f, vec3(corner));\n"
    "        ivec3 p = lo + corner;\n"
    "        int j = (p.x + side * (p.y + side * p.z)) * channels;\n"
    "        vec3 rgb = vec3(dot(u_indirect_field[j], basis),\n"
    "                        dot(u_indirect_field[j + 1], basis),\n"
    "                        dot(u_indirect_field[j + 2], basis));\n"
    "        sum += rgb * (w.x * w.y * w.z);\n"
    "    }\n"
    "    return max(sum, vec3(0.0)) * (1.0 - smoothstep(1.0, 2.0, edge));\n"
    "}\n"
    "vec3 proxy_light(int j, vec3 normal, vec3 travel)\n"
    "{\n"
    "    vec3 diffuse = u_indirect_spheres[j + 1].rgb;\n"
    "    vec3 emitted = u_indirect_spheres[j + 2].rgb;\n"
    "    return emitted + diffuse * u_sun * max(dot(normal, -travel), 0.0);\n"
    "}\n"
    /* One projected disc per sphere. Use the surface point facing this receiver
     * for the live sun response, and bound the projected area inside a sphere. */
    "vec3 indirect_diffuse(vec3 n, vec3 travel)\n"
    "{\n"
    "    vec3 sum = vec3(0.0);\n"
    "    if (u_indirect.x > 0.0) sum = u_indirect.x * baked_diffuse(n);\n"
    "    if (u_indirect.y <= 0.0) return sum;\n"
    "    for (int i = 0; i < int(u_indirect.w); ++i) {\n"
    "        int j = i * sphere_rows;\n"
    "        vec4 s = u_indirect_spheres[j];\n"
    "        vec3 delta = s.xyz - v_world;\n"
    "        float distance2 = max(dot(delta, delta), EPS);\n"
    "        vec3 dir = delta * inversesqrt(distance2);\n"
    "        float area = min(1.0, s.w * s.w / distance2);\n"
    "        float gain = u_indirect.y * area * max(dot(n, dir), 0.0);\n"
    "        sum += gain * proxy_light(j, -dir, travel);\n"
    "    }\n"
    "    return sum;\n"
    "}\n"
    /* Intersect a unit reflection ray with each sphere. Use the exit root from
     * inside a proxy. A miss or a fully rough finish preserves the original sky. */
    "vec3 traced_reflection(vec3 sky, vec3 ray, vec3 travel, float rough)\n"
    "{\n"
    "    float nearest = -1.0;\n"
    "    vec3 result = sky;\n"
    "    for (int i = 0; i < int(u_indirect.w); ++i) {\n"
    "        int j = i * sphere_rows;\n"
    "        vec4 s = u_indirect_spheres[j];\n"
    "        vec3 delta = s.xyz - v_world;\n"
    "        float along = dot(delta, ray);\n"
    "        vec3 radial = delta - along * ray;\n"
    "        float square = s.w * s.w - dot(radial, radial);\n"
    "        if (square < 0.0) continue;\n"
    "        float chord = sqrt(square);\n"
    "        float t = along > chord ? along - chord : along + chord;\n"
    "        if (t <= EPS || (nearest > 0.0 && t >= nearest)) continue;\n"
    "        nearest = t;\n"
    "        vec3 hit = t * ray - delta;\n"
    "        result = proxy_light(j, hit / max(length(hit), EPS), travel);\n"
    "    }\n"
    "    return mix(sky, result, u_indirect.z * (1.0 - rough));\n"
    "}\n"
    "vec3 material_emission()\n"
    "{\n"
    "    if (!u_has_emissive) return u_emissive;\n"
    "    return u_emissive * texture(u_emissive_map, v_uv).rgb;\n"
    "}\n"
    "vec3 mapped_normal(vec3 n)\n"
    "{\n"
    "    if (!u_has_normal || u_normal_scale == 0.0) return n;\n"
    "    vec3 data = texture(u_normal_map, v_uv).rgb;\n"
    "    vec2 xy = clamp((data.xy * 255.0 - 128.0) / 127.0, -1.0, 1.0);\n"
    "    if (max(abs(xy.x), abs(xy.y)) < EPS && data.z > 0.5) return n;\n"
    "    vec3 t = v_tangent.xyz - n * dot(n, v_tangent.xyz);\n"
    "    if (dot(t, t) < EPS || abs(v_tangent.w) < EPS) return n;\n"
    "    t = normalize(t);\n"
    "    vec3 b = sign(v_tangent.w) * cross(n, t);\n"
    "    float divisor = max(1.0, abs(u_normal_scale));\n"
    "    vec3 local = vec3(xy * (u_normal_scale / divisor), (data.z * 2.0 - 1.0) / divisor);\n"
    "    vec3 mapped = mat3(t, b, n) * local;\n"
    "    return dot(mapped, mapped) > EPS ? normalize(mapped) : n;\n"
    "}\n"
    "vec3 reflected_sky(vec3 v, vec3 n, float rough, vec3 ambient)\n"
    "{\n"
    "    vec3 fallback = u_day ? ambient : u_sky_ambient;\n"
    "    if (u_reflection_strength == 0.0) return fallback;\n"
    "    float face_size = float(textureSize(u_reflection_probe, 0).x);\n"
    "    float lod = rough * floor(log2(face_size));\n"
    "    vec3 direction = reflect(-v, n);\n"
    "    vec3 probe = textureLod(u_reflection_probe, direction, lod).rgb;\n"
    "    return mix(fallback, probe * u_reflection_intensity, u_reflection_strength);\n"
    "}\n"
    /* Resolve material textures once, even when several emitters overlap. */
    "struct Surface { vec3 diffuse, f0, v; float a2; };\n"
    "vec3 direct_light(Surface s, vec3 n, vec3 l, vec3 energy, float weight)\n"
    "{\n"
    "    if (!u_ggx) return s.diffuse * energy * (max(dot(n, l), 0.0) * weight);\n"
    "    vec3 v = s.v;\n"
    "    float a2 = s.a2;\n"
    "    float nl = clamp(dot(n, l), 0.0, 1.0);\n"
    "    float nv = clamp(dot(n, v), 0.0, 1.0);\n"
    "    if (nl <= 0.0 || nv <= 0.0) return vec3(0.0);\n"
    "    vec3 h = normalize(v + l);\n"
    "    float nh = clamp(dot(n, h), 0.0, 1.0);\n"
    "    float vh = clamp(dot(v, h), 0.0, 1.0);\n"
    "    float d = (1.0 - nh * nh) + nh * nh * a2;\n"
    "    float distribution = a2 / (PI * d * d);\n"
    "    float smithV = nl * sqrt(nv * nv * (1.0 - a2) + a2);\n"
    "    float smithL = nv * sqrt(nl * nl * (1.0 - a2) + a2);\n"
    "    float visibility = 0.5 / max(smithV + smithL, EPS);\n"
    "    vec3 f = s.f0 + (1.0 - s.f0) * pow(1.0 - vh, 5.0);\n"
    "    vec3 brdf = (1.0 - f) * s.diffuse / PI + distribution * visibility * f;\n"
    "    return energy * (PI * nl * weight) * brdf;\n"
    "}\n"
    "#ifdef LOCAL_LIGHTS\n"
    "vec3 local_lights(Surface s, vec3 normal)\n"
    "{\n"
    "    vec3 sum = vec3(0.0);\n"
    "    for (int i = 0; i < u_local_count; i++) {\n"
    "        vec4 p = u_local[i * rows];\n"
    "        vec4 energy = u_local[i * rows + 1];\n"
    "        vec4 axis = u_local[i * rows + 2];\n"
    "        vec3 delta = p.xyz - v_world;\n"
    "        float d = length(delta);\n"
    "        if (d >= p.w) continue;\n"
    /* A coincident emitter has no incident direction. Use normal incidence at the cap. */
    "        vec3 L = d > 0.0 ? delta / d : normal;\n"
    "        float cone = energy.w == pointMarker ? 1.0 :\n"
    "            smoothstep(axis.w, energy.w, dot(axis.xyz, -L));\n"
    "        float ratio = d / p.w;\n"
    "        float q = ratio * ratio;\n"
    "        float window = 1.0 - q * q;\n"
    "        float falloff = window / max(d, minDistance);\n"
    "        sum += direct_light(s, normal, L, energy.rgb, cone * falloff * falloff);\n"
    "    }\n"
    "    return sum;\n"
    "}\n"
    "#endif\n"
    "void main()\n"
    "{\n"
    "    vec3 normal = normalize(v_normal);\n"
    "    vec3 travel = u_light_dir / max(length(u_light_dir), 1e-20);\n"
    "    vec2 gradient = shadow_gradient();\n"
    "    int layer = 0;\n"
    "    float shadow = shadow_attenuation(gradient, layer);\n"
    "    if (u_ggx) normal = mapped_normal(normal);\n"
    /* Cross two waves whose periods divide the phase wrap. The slope is bounded
     * to keep even an almost horizontal shading normal away from zero. */
    "    if (u_water.w > 0.0) {\n"
    "        vec2 phase = v_world.xz * vec2(3.0, 5.0) + vec2(u_phase, -2.0 * u_phase);\n"
    "        vec2 slope = 0.5 * u_water.w * cos(phase);\n"
    "        normal = normalize(normal + vec3(slope.x, 0.0, slope.y));\n"
    "    }\n"
    "    vec3 ambient = ambient_light(normal);\n"
    "    vec3 diffuse_light = ambient + indirect_diffuse(normal, travel);\n"
    "    vec3 sun = u_sun * u_weights.x;\n"
    "    vec4 texel = texture(u_albedo, v_uv);\n"
    "    vec3 albedo = texel.rgb * u_tint * v_tint * u_response.x * u_water.rgb;\n"
    "    vec3 base = shadow_tint(albedo, layer);\n"
    "    Surface surface = Surface(base, vec3(0.0), vec3(0.0), 1.0);\n"
    "    vec3 lit;\n"
    "    if (u_ggx) {\n"
    "        base = clamp(base, 0.0, 1.0);\n"
    "        vec2 factors = vec2(u_roughness, u_metallic);\n"
    "        float occlusion = 1.0;\n"
    "        if (u_has_packed) {\n"
    "            vec3 orm = texture(u_packed_map, v_uv).rgb;\n"
    "            factors *= orm.gb;\n"
    "            occlusion = mix(1.0, orm.r, u_occlusion_strength);\n"
    "        }\n"
    "        float rough = clamp(factors.x * u_response.y, MIN_ROUGHNESS, 1.0);\n"
    "        float alpha = rough * rough;\n"
    "        surface.a2 = alpha * alpha;\n"
    "        surface.f0 = mix(vec3(u_response.z), base, factors.y);\n"
    "        surface.diffuse = base * (1.0 - factors.y);\n"
    "        vec3 eye = u_eye - v_world;\n"
    "        surface.v = eye / max(length(eye), EPS);\n"
    "        vec3 specular = reflected_sky(surface.v, normal, rough, ambient);\n"
    "        if (u_indirect.z > 0.0 && rough < 1.0 && dot(surface.v, surface.v) > EPS)\n"
    "            specular = traced_reflection(specular, reflect(-surface.v, normal),\n"
    "                                         travel, rough);\n"
    "        lit = (surface.diffuse * diffuse_light + surface.f0 * specular) * occlusion;\n"
    "        lit *= u_weights.y;\n"
    "        lit += material_emission();\n"
    "        lit += direct_light(surface, normal, -travel, sun, shadow);\n"
    "    } else {\n"
    "        float ndotl = max(dot(normal, -travel), 0.0) * shadow;\n"
    "        lit = base * (diffuse_light * u_weights.y + sun * ndotl);\n"
    "    }\n"
    /* Sample all maps before a cutout discards neighbours needed for mip derivatives. */
    "#ifdef MESH_DISCARD\n"
    "    if (dot(vec4(v_world, 1.0), u_clip_plane) < 0.0) discard;\n"
    "    if (texel.a < u_cutoff) discard;\n"
    "#endif\n"
    "#ifdef LOCAL_LIGHTS\n"
    "    lit += local_lights(surface, normal) * u_weights.z;\n"
    "#endif\n"
    "    f_color = vec4(fog_surface(lit), u_coverage ? texel.a : 1.0);\n"
    /* The capture already contains fog along the reflected ray. Map the surface
     * point through the saved camera even if the current camera has turned. */
    "    if (u_planar_strength > 0.0) {\n"
    "        vec4 clip = u_planar_clip * vec4(v_world, 1.0);\n"
    "        if (clip.w > 0.0) {\n"
    "            vec2 uv = 0.5 + 0.5 * clip.xy / clip.w;\n"
    "            vec3 reflected = textureLod(u_planar_map, uv, 0.0).rgb;\n"
    "            f_color.rgb = mix(f_color.rgb, reflected, u_planar_strength);\n"
    "        }\n"
    "    }\n"
    "    if (u_opacity >= 0.0) f_color *= texel.a * u_opacity;\n"
    "}\n";

/* Both shadow programs clamp after skinning and projection. Clamping each vertex
 * changes the interpolated depth of a triangle crossing the slice's near plane.
 * Part of its shadow can disappear unless the triangle is split at the plane. */
#define GLSL_SHADOW_POSITION                                                       \
    "    vec4 position = vec4(a_position, 1.0);\n"                                \
    "    if (u_skinned) position = skin_matrix() * position;\n"                   \
    "    gl_Position = u_mvp * position;\n"                                      \
    "    if (u_clamp_near) gl_Position.z = max(gl_Position.z, -gl_Position.w);\n"

const char GLSL_CUTOUT_VERT[] =
    GLSL_SKIN
    "in vec3 a_position;\n"
    "in vec2 a_uv;\n"
    "uniform mat4 u_mvp;\n"
    "uniform bool u_clamp_near;\n"
    "out vec2 v_uv;\n"
    "void main()\n"
    "{\n"
    "    v_uv = a_uv;\n"
    GLSL_SHADOW_POSITION
    "}\n";

const char GLSL_CUTOUT_FRAG[] =
    "in vec2 v_uv;\n"
    "uniform sampler2D u_albedo;\n"
    "uniform float u_cutoff;\n"
    "void main()\n"
    "{\n"
    "    if (texture(u_albedo, v_uv).a < u_cutoff) discard;\n"
    "}\n";

/* Share all lighting math. An opaque, unclipped view can also omit both discards,
 * allowing the GPU to reject hidden samples before shading them. */
const char *const GLSL_MESH_FRAG = GLSL_LOCAL_FRAG + (sizeof(GLSL_LOCAL_PREFIX) - 1);
const char *const GLSL_OPAQUE_FRAG =
    GLSL_LOCAL_FRAG + (sizeof(GLSL_LOCAL_PREFIX GLSL_MASK_PREFIX) - 1);

const char GLSL_SKY_VERT[] =
    "in vec3 a_position;\n"
    "uniform mat4 u_view_proj;\n"
    "out vec3 v_dir;\n"
    "void main()\n"
    "{\n"
    "    v_dir = a_position;\n"
    "    vec4 clip = u_view_proj * vec4(a_position, 1.0);\n"
    "    gl_Position = clip.xyww;\n"
    "}\n";

const char GLSL_SKY_FRAG[] =
    "in vec3 v_dir;\n"
    "uniform samplerCube u_sky;\n"
    "uniform float u_sky_intensity;\n"
    "out vec4 f_color;\n"
    "void main()\n"
    "{\n"
    "    f_color = vec4(texture(u_sky, normalize(v_dir)).rgb * u_sky_intensity, 1.0);\n"
    "}\n";

const char GLSL_LINE_VERT[] =
    GLSL_SKIN
    "in vec3 a_position;\n"
    "uniform mat4 u_mvp;\n"
    "uniform bool u_clamp_near;\n"
    "void main()\n"
    "{\n"
    GLSL_SHADOW_POSITION
    "}\n";

const char GLSL_LINE_FRAG[] =
    "uniform vec3 u_color;\n"
    "out vec4 f_color;\n"
    "void main()\n"
    "{\n"
    "    f_color = vec4(u_color, 1.0);\n"
    "}\n";

/* Five overlapping 2x2 groups from the Call of Duty 13-tap footprint. Karis weighting
 * suppresses bright outliers only on the first level. Normalize to preserve flat fields. */
const char GLSL_BLOOM_DOWN[] =
    "in vec2 v_uv;\n"
    "uniform highp sampler2D u_scene;\n"
    "uniform bool u_first;\n"
    "out vec4 f_color;\n"
    "vec4 group_weight(vec3 rgb, float area)\n"
    "{\n"
    "    float luma = dot(rgb, vec3(0.2126, 0.7152, 0.0722));\n"
    "    float weight = u_first ? area / (1.0 + max(luma, 0.0)) : area;\n"
    "    return vec4(rgb * weight, weight);\n"
    "}\n"
    "vec3 tap(vec2 offset)\n"
    "{\n"
    "    vec2 size = vec2(textureSize(u_scene, 0));\n"
    "    return texture(u_scene, v_uv + offset / size).rgb;\n"
    "}\n"
    "void main()\n"
    "{\n"
    "    vec3 nw = tap(vec2(-2, 2));\n"
    "    vec3 n  = tap(vec2( 0, 2));\n"
    "    vec3 ne = tap(vec2( 2, 2));\n"
    "    vec3 w  = tap(vec2(-2, 0));\n"
    "    vec3 c  = tap(vec2( 0, 0));\n"
    "    vec3 e  = tap(vec2( 2, 0));\n"
    "    vec3 sw = tap(vec2(-2,-2));\n"
    "    vec3 s  = tap(vec2( 0,-2));\n"
    "    vec3 se = tap(vec2( 2,-2));\n"
    "    vec3 inner = tap(vec2(-1,1)) + tap(vec2(1,1)) + tap(vec2(-1,-1)) + tap(vec2(1,-1));\n"
    "    vec4 sum = group_weight(inner * 0.25, 0.5);\n"
    "    sum += group_weight((nw+n+w+c) * 0.25, 0.125);\n"
    "    sum += group_weight((ne+n+e+c) * 0.25, 0.125);\n"
    "    sum += group_weight((sw+s+w+c) * 0.25, 0.125);\n"
    "    sum += group_weight((se+s+e+c) * 0.25, 0.125);\n"
    "    f_color = vec4(sum.rgb / sum.a, 1.0);\n"
    "}\n";

/* Separable [1 2 1] weights reconstructed in one draw. The caller supplies the relative
 * weight of the accumulated coarse levels, then the requested mix for the final draw. */
const char GLSL_BLOOM_UP[] =
    "in vec2 v_uv;\n"
    "uniform highp sampler2D u_scene;\n"
    "uniform highp sampler2D u_detail;\n"
    "uniform float u_weight;\n"
    "out vec4 f_color;\n"
    "void main()\n"
    "{\n"
    "    vec2 p = 1.0 / vec2(textureSize(u_scene, 0));\n"
    "    vec2 dx = vec2(p.x, 0.0);\n"
    "    vec2 dy = vec2(0.0, p.y);\n"
    "    vec3 tent = 4.0 * texture(u_scene, v_uv).rgb;\n"
    "    tent += 2.0 * (texture(u_scene, v_uv + dx).rgb + texture(u_scene, v_uv - dx).rgb);\n"
    "    tent += 2.0 * (texture(u_scene, v_uv + dy).rgb + texture(u_scene, v_uv - dy).rgb);\n"
    "    tent += texture(u_scene, v_uv + dx + dy).rgb + texture(u_scene, v_uv - dx + dy).rgb;\n"
    "    tent += texture(u_scene, v_uv + dx - dy).rgb + texture(u_scene, v_uv - dx - dy).rgb;\n"
    "    vec3 detail = texture(u_detail, v_uv).rgb;\n"
    "    f_color = vec4(mix(detail, tent / 16.0, u_weight), 1.0);\n"
    "}\n";

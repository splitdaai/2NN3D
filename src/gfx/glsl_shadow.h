#ifndef NN_GFX_GLSL_SHADOW_H
#define NN_GFX_GLSL_SHADOW_H

/* Curved horizon limit as in daylight_air_mass. A finite surface integrates
 * only the column in front of it. Negative distance denotes a sky ray. */
#define GLSL_AIR \
    "uniform vec4 u_optical_depth;\n" \
    "uniform float u_sky_gain;\n" \
    "vec3 scatter_air(vec3 ray, float distanceM, vec3 surface) {\n" \
    "    const vec2 heights = vec2(8000.0, 1200.0);\n" \
    "    const vec2 curve = heights * (2.0 / (3.14159265 * 6371000.0));\n" \
    "    float h = clamp(ray.y, 0.0, 1.0);\n" \
    "    vec2 mass = inversesqrt(mix(curve, vec2(1.0), h * h));\n" \
    "    if (distanceM >= 0.0)\n" \
    "        mass *= 1.0 - exp(-distanceM / (heights * mass));\n" \
    "    vec3 molecules = u_optical_depth.rgb * mass.x;\n" \
    "    float aerosol = u_optical_depth.a * mass.y;\n" \
    "    vec3 depth = molecules + aerosol;\n" \
    "    float mu = clamp(dot(ray, -u_light_dir), -1.0, 1.0);\n" \
    /* Rayleigh and Henyey-Greenstein phase functions times pi, matching \
     * the renderer's normal-incidence Lambert sun units. */ \
    "    const float g = 0.76;\n" \
    "    float d = 1.0 + g*g - 2.0*g*mu;\n" \
    "    float forwardPhase = 0.25 * (1.0 - g*g) * inversesqrt(d) / d;\n" \
    "    float rayleigh = 0.1875 * (1.0 + mu*mu);\n" \
    "    vec3 phase = (rayleigh*molecules + forwardPhase*aerosol) / max(depth, vec3(1e-20));\n" \
    "    vec3 source = (u_sun * u_sky_gain) * phase;\n" \
    "    vec3 result = mix(source, surface, exp(-depth));\n" \
    "    if (distanceM < 0.0) result += u_sun * smoothstep(0.99996, 0.99999, mu);\n" \
    "    return result;\n" \
    "}\n"

/* Project the fragment centre onto the world camera plane. The same sky radiance
 * function serves the background and the horizon colour seen through distance fog. */
#define GLSL_DAY_RADIANCE                                                      \
    GLSL_AIR                                                                  \
    "uniform mat3 u_rays;\n"                                                  \
    "uniform vec3 u_zenith, u_horizon;\n"                                     \
    "vec3 sky_radiance(vec3 ray) {\n"                                         \
    "    if (u_optical_depth.r > 0.0) return scatter_air(ray, -1.0, vec3(0.0));\n" \
    "    float height = clamp(ray.y, 0.0, 1.0);\n"                            \
    "    float facing = max(dot(ray, -u_light_dir), 0.0);\n"                  \
    "    float glow = 0.24 * pow(facing, 12.0);\n"                           \
    "    float disc = smoothstep(0.9992, 0.9998, facing);\n"                  \
    "    return mix(u_horizon, u_zenith, height) + u_sun * (glow + disc);\n"  \
    "}\n"

/* Both receivers use the same eye height, ambient hemisphere and fog integral. */
#define GLSL_DAYLIGHT \
    "uniform bool u_day;\n" \
    "uniform vec3 u_ground;\n" \
    "uniform vec3 u_eye;\n" \
    "uniform float u_falloff;\n" \
    GLSL_DAY_RADIANCE \
    /* The first omitted term of log((1 - exp(-q)) / q) is -q^4 / 2880, \
     * below 3.5e-8 in magnitude over this interval. As in daylight_fog, \
     * optical depth exp(3) leaves less than 2e-9 of the surface visible. */ \
    "float height_visibility(float dy) {\n" \
    "    const float SERIES_LIMIT = 0.1;\n" \
    "    const float LOG_LINEAR = -0.5;\n" \
    "    const float LOG_QUADRATIC = 1.0 / 24.0;\n" \
    "    const float LOG_OPAQUE = 3.0;\n" \
    "    float q = abs(u_falloff * dy);\n" \
    "    float logMean = q < SERIES_LIMIT ? q * (q * LOG_QUADRATIC + LOG_LINEAR) :\n" \
    "        log(1.0 - exp(-q)) - log(u_falloff) - log(abs(dy));\n" \
    "    float lower = u_eye.y + min(dy, 0.0);\n" \
    "    float logDepth = log(u_fog_density) - log(gl_FragCoord.w) + logMean;\n" \
    "    return exp(-exp(min(logDepth - u_falloff * lower, LOG_OPAQUE)));\n" \
    "}\n" \
    "vec3 ambient_light(vec3 normal) {\n" \
    "    if (u_day) return mix(u_ground, u_zenith, normal.y * 0.5 + 0.5);\n" \
    "    return vec3(u_ambient);\n" \
    "}\n" \
    /* A dry surface skips fog, but still needs premultiplied alpha in the blended pass. */ \
    "vec3 fog_surface(vec3 surface) {\n" \
    "    if (u_day && u_optical_depth.r > 0.0) {\n" \
    "        vec3 dir = u_rays * vec3(gl_FragCoord.xy, 1.0);\n" \
    "        return scatter_air(normalize(dir), length(dir) / gl_FragCoord.w, surface);\n" \
    "    }\n" \
    "    if (u_fog_density == 0.0) return surface;\n" \
    "    vec3 fog = u_fog_color;\n" \
    "    float dy = 0.0;\n" \
    "    if (u_day) {\n" \
    "        vec3 ray = u_rays * vec3(gl_FragCoord.xy, 1.0);\n" \
    "        dy = ray.y / gl_FragCoord.w;\n" \
    "        vec3 flatRay = vec3(ray.x, 0.0, ray.z);\n" \
    "        fog = sky_radiance(flatRay / max(length(flatRay), 1e-20));\n" \
    "    }\n" \
    "    float visibility = u_day && u_falloff > 0.0 ?\n" \
    "        height_visibility(dy) : exp(-u_fog_density / gl_FragCoord.w);\n" \
    "    return mix(fog, surface, visibility);\n" \
    "}\n"

/* Shared receiver shading. Call shadow_gradient before any alpha discard so
 * derivatives see all four fragments. Rejected texels can skip the taps. */
#define GLSL_SHADOW_TEST \
    "uniform highp sampler2D u_shadow_map;\n" \
    "uniform float u_shadow_strength;\n" \
    "uniform float u_shadow_bias;\n" \
    "uniform bool u_shadow_filtered;\n" \
    "uniform int u_shadow_layers;\n" \
    "uniform bool u_shadow_debug;\n" \
    "uniform vec4 u_shadow_splits;\n" \
    "uniform vec4 u_shadow_transform[4];\n" \
    /* Derivatives must precede the per-fragment cascade selection. Each tile \
     * scales xy and depth by the same factor, so the depth gradient is invariant. */ \
    "vec2 shadow_gradient()\n" \
    "{\n" \
    "    if (u_shadow_strength <= 0.0) return vec2(0.0);\n" \
    "    vec3 dx = dFdx(v_shadow);\n" \
    "    vec3 dy = dFdy(v_shadow);\n" \
    "    float det = dx.x * dy.y - dx.y * dy.x;\n" \
    "    if (det == 0.0) return vec2(0.0);\n" \
    "    return vec2(dy.y * dx.z - dx.y * dy.z, dx.x * dy.z - dy.x * dx.z) / det;\n" \
    "}\n" \
    /* Clamp each comparison to its own tile before applying the atlas origin. \
     * Correct depth at the actual sampled centre, including duplicated edge taps. */ \
    "float shadow_tap(vec3 pos, ivec2 p, ivec2 dim, ivec2 origin, vec2 gradient)\n" \
    "{\n" \
    "    p = clamp(p, ivec2(0), dim - 1);\n" \
    "    vec2 offset = (vec2(p) + 0.5) / vec2(dim) - pos.xy;\n" \
    "    float receiver = pos.z + min(dot(gradient, offset), 0.0);\n" \
    "    float z = texelFetch(u_shadow_map, p + origin, 0).r;\n" \
    "    return receiver - u_shadow_bias > z ? 1.0 : 0.0;\n" \
    "}\n" \
    "float shadow_coverage(vec3 pos, ivec2 dim, ivec2 origin, vec2 gradient)\n" \
    "{\n" \
    "    vec2 grid = pos.xy * vec2(dim);\n" \
    "    if (!u_shadow_filtered) return shadow_tap(pos, ivec2(grid), dim, origin, gradient);\n" \
    "    ivec2 low = ivec2(floor(grid - 0.5));\n" \
    "    vec2 f = fract(grid - 0.5);\n" \
    "    float a = shadow_tap(pos, low, dim, origin, gradient);\n" \
    "    float b = shadow_tap(pos, low + ivec2(1, 0), dim, origin, gradient);\n" \
    "    float c = shadow_tap(pos, low + ivec2(0, 1), dim, origin, gradient);\n" \
    "    float d = shadow_tap(pos, low + ivec2(1, 1), dim, origin, gradient);\n" \
    "    return mix(mix(a, b, f.x), mix(c, d, f.x), f.y);\n" \
    "}\n" \
    "float shadow_attenuation(vec2 gradient, out int layer)\n" \
    "{\n" \
    "    layer = 0;\n" \
    "    if (u_shadow_strength <= 0.0) return 1.0;\n" \
    "    vec3 pos = v_shadow;\n" \
    "    ivec2 dim = textureSize(u_shadow_map, 0);\n" \
    "    ivec2 origin = ivec2(0);\n" \
    "    if (u_shadow_layers > 0) {\n" \
    "        float depth = 1.0 / gl_FragCoord.w;\n" \
    "        vec4 crossed = vec4(greaterThan(vec4(depth), u_shadow_splits));\n" \
    "        layer = int(dot(crossed, vec4(1.0)));\n" \
    "        vec4 m = u_shadow_transform[min(layer, u_shadow_layers - 1)];\n" \
    "        pos = pos * m.w + m.xyz;\n" \
    "        dim /= 2;\n" \
    "        origin = dim * ivec2(layer % 2, layer / 2);\n" \
    "    }\n" \
    "    if ((u_shadow_layers == 0 || layer < u_shadow_layers) &&\n" \
    "        all(greaterThanEqual(pos, vec3(0.0))) && all(lessThanEqual(pos, vec3(1.0)))) {\n" \
    "        float coverage = shadow_coverage(pos, dim, origin, gradient);\n" \
    "        return 1.0 - u_shadow_strength * coverage;\n" \
    "    }\n" \
    "    return 1.0;\n" \
    "}\n" \
    "vec3 shadow_tint(vec3 albedo, int layer)\n" \
    "{\n" \
    "    if (u_shadow_debug && layer < u_shadow_layers && u_shadow_strength > 0.0) {\n" \
    "        vec3 tint = layer == 0 ? vec3(1,0,0) : layer == 1 ? vec3(0,1,0)\n" \
    "                  : layer == 2 ? vec3(0,0,1) : vec3(1,1,0);\n" \
    "        albedo = mix(albedo, tint, 0.4);\n" \
    "    }\n" \
    "    return albedo;\n" \
    "}\n"

#endif /* NN_GFX_GLSL_SHADOW_H */

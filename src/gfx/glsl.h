#ifndef NN_GFX_GLSL_H
#define NN_GFX_GLSL_H

/* glsl.h: the renderer's built-in program sources. Internal to gfx.
 * Sources carry no #version line; shader_build prepends the dialect. */

#define GLSL_VECTORS_PER_LIGHT 3
/* World centre and radius, albedo, emission. */
#define GLSL_VECTORS_PER_SPHERE 3
/* Stringified in the fragment program, outside the legal range of inner spot cosines. */
#define GLSL_POINT_MARKER (-1.0)
/* Shared by the double-precision origin reduction and the fragment lattice. */
#define GLSL_GRAIN_CELLS 4096
extern const char GLSL_MESH_VERT[];
extern const char GLSL_LAMBERT_FRAG[];
extern const char *const GLSL_SCALAR_FRAG;
extern const char *const GLSL_HYBRID_FRAG;
extern const char *const GLSL_LOCAL_FRAG;
extern const char *const GLSL_MESH_FRAG;
extern const char *const GLSL_OPAQUE_FRAG;

/* Opaque or alpha-tested instanced surfaces with optional wind. */
extern const char *const GLSL_INSTANCE_VERT;
extern const char GLSL_INSTANCE_FACE_VERT[];
extern const char GLSL_INSTANCE_FRAG[];
extern const char GLSL_INSTANCE_SOLID_FRAG[];
extern const char GLSL_INSTANCE_PLAIN_FRAG[];
extern const char GLSL_INSTANCE_FACE_FRAG[];

/* Depth-only alpha-tested casters. */
extern const char GLSL_CUTOUT_VERT[];
extern const char GLSL_CUTOUT_FRAG[];

/* Cubemap sky drawn at the far plane. Uniforms: u_view_proj, u_sky, u_sky_intensity. */
extern const char GLSL_SKY_VERT[];
extern const char GLSL_SKY_FRAG[];

/* Fullscreen analytic sky. Its gradient and sun are shared with the mesh fog. */
extern const char GLSL_DAY_VERT[];
extern const char GLSL_DAY_FRAG[];

/* Threshold-free downsample and tent reconstruction for the linear scene. */
extern const char GLSL_BLOOM_DOWN[];
extern const char GLSL_BLOOM_UP[];

/* Flat-coloured lines. Uniforms: u_mvp, u_color. */
extern const char GLSL_LINE_VERT[];
extern const char GLSL_LINE_FRAG[];

#endif /* NN_GFX_GLSL_H */

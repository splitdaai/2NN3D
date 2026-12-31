#ifndef NN_RENDER_UNITS_H
#define NN_RENDER_UNITS_H

/* Mesh colour and caster depth are sampled simultaneously by the material shader. */
enum {
    RENDER_UNIT_ALBEDO = 0,
    RENDER_UNIT_SHADOW = 1,
    RENDER_UNIT_NORMAL = 2,
    RENDER_UNIT_PACKED = 3,
    RENDER_UNIT_EMISSIVE = 4,
    RENDER_UNIT_REFLECTION = 5,
    RENDER_UNIT_PLANAR = 6,
    RENDER_UNIT_IBL = 7,
    RENDER_UNIT_FORWARD = 12,
    RENDER_UNIT_SCREEN_COLOR = 13,
    RENDER_UNIT_SCREEN_DEPTH = 14,
    /* Fullscreen passes reuse both units after the last mesh has been drawn. */
    RENDER_UNIT_SCENE = RENDER_UNIT_ALBEDO,
    RENDER_UNIT_DETAIL = RENDER_UNIT_SHADOW
};

#endif /* NN_RENDER_UNITS_H */

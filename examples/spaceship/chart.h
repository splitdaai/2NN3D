#ifndef SPACESHIP_CHART_H
#define SPACESHIP_CHART_H

#include "nn3d/web_inset.h"
#include "view.h"

enum {
    CHART_MARGIN_PX = 18,
    CHART_SIZE_PX = 184,
    CHART_MIN_VIEW_PX = CHART_SIZE_PX + 3 * CHART_MARGIN_PX
};

/* Submit the current route, progress and presented pose on a live game canvas.
 * The optional chart owns no flight state. */
bool chart_present(web_inset_t *inset, const spaceship_course_t *course,
                   const scene_t *display, const spaceship_pilot_t *pilot);

/* Label the chart with the active gate range and vertical correction on the game HUD. */
bool chart_label(renderer_t *renderer, hud_view_t view, const spaceship_route_t *route,
                 const spaceship_pilot_t *pilot);

/* Borrow the shared arrow mesh until web_inset_deinit. */
bool chart_init(web_inset_t *inset, bool request_gpu);

#endif /* SPACESHIP_CHART_H */

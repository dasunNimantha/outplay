#pragma once
/* Animated values: each frame a value moves a fixed fraction of the way to its target (exponential
 * ease-out, frame-rate independent). Screens redraw every frame while any of theirs is moving. */
#include <math.h>
#include <stdbool.h>

typedef struct {
    float value, target;
} Motion;

/* Speeds (per second): higher settles faster. */
#define MOTION_SNAPPY 18.0f
#define MOTION_SMOOTH 11.0f
#define MOTION_GENTLE 7.0f

static inline void motion_to(Motion *m, float target) { m->target = target; }
static inline void motion_snap(Motion *m, float value) { m->value = m->target = value; }

/* Advances by dt seconds; true while still moving. */
static inline bool motion_step(Motion *m, float dt, float speed) {
    float gap = m->target - m->value;
    if (fabsf(gap) < 0.01f) {
        m->value = m->target;
        return false;
    }
    m->value += gap * (1.0f - expf(-speed * dt));
    return true;
}

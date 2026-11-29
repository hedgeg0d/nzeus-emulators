/* Wrap-safe SELECT hold timer, including a press at tick zero. */
#ifndef NZEUS_SELECT_HOLD_H
#define NZEUS_SELECT_HOLD_H
#include <stdint.h>

typedef struct { uint32_t since; int active; } SelectHold;

static inline void select_hold_start(SelectHold *hold, uint32_t now)
{
	hold->since = now;
	hold->active = 1;
}

static inline int select_hold_due(const SelectHold *hold, uint32_t now, uint32_t delay)
{
	return hold->active && (uint32_t)(now - hold->since) >= delay;
}

static inline void select_hold_cancel(SelectHold *hold) { hold->active = 0; }
#endif

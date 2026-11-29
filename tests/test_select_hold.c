/* Regression tests for the timer used by both game players. */
#include <assert.h>
#include <stdint.h>
#include "select_hold.h"

int main(void)
{
	SelectHold h = {0};
	assert(!select_hold_due(&h, 0, 2000));
	/* An even tick used to be rounded forward, causing unsigned underflow. */
	select_hold_start(&h, 100);
	assert(!select_hold_due(&h, 100, 2000));
	assert(!select_hold_due(&h, 2099, 2000));
	assert(select_hold_due(&h, 2100, 2000));
	select_hold_cancel(&h);
	assert(!select_hold_due(&h, 5000, 2000));
	select_hold_start(&h, 0);
	assert(!select_hold_due(&h, 1, 2000));
	assert(select_hold_due(&h, 2000, 2000));
	select_hold_start(&h, UINT32_MAX - 999);
	assert(!select_hold_due(&h, 999, 2000));
	assert(select_hold_due(&h, 1000, 2000));
	return 0;
}

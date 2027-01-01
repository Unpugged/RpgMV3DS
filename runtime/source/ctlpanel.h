#pragma once
#include <stdbool.h>

/* The controls and screen-size panels: two buttons in the corner of the bottom screen open them, and
 * one then fills the bottom screen until its X is tapped. The game is paused meanwhile. A third button
 * saves a screenshot of the top screen (screenshot.h). */

/* Draw the corner buttons (over the log console's banner). */
void ctlpanel_draw_button(void);

/* Call once per frame, after the frame is shown. Returns at once unless a corner button was
 * tapped; then it runs the panel and returns when it's closed. True if it ran. */
bool ctlpanel_update(void);

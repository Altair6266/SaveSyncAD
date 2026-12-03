// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef SX_BUTTON_HINTS_H
#define SX_BUTTON_HINTS_H
#include <vita2d.h>

/* Inline vector buttons, independent of font glyph coverage. Supported tokens:
 * {cross}, {circle}, {square}, {triangle}, {dpad}, {L}, {R}, {select}, {start}.
 * y is the text baseline; max_width includes both the text and the buttons. */
void sx_draw_hint(vita2d_pgf *font, float x, float y, unsigned color,
                  float scale, float max_width, const char *hint);
#endif

// SPDX-License-Identifier: GPL-3.0-or-later
#include "button_hints.h"
#include <math.h>
#include <string.h>

enum { B_CROSS, B_CIRCLE, B_SQUARE, B_TRIANGLE, B_DPAD, B_L, B_R, B_SELECT, B_START };
static const char *const tokens[] = {
    "{cross}", "{circle}", "{square}", "{triangle}", "{dpad}", "{L}", "{R}", "{select}", "{start}"
};
static int button_at(const char *p, size_t *len)
{
    if (*p != '{') return -1;
    for (int i = 0; i < 9; i++) {
        size_t n = strlen(tokens[i]);
        if (!strncmp(p, tokens[i], n)) { *len = n; return i; }
    }
    return -1;
}
static const char *button_label(int b)
{
    return b == B_L ? "L" : b == B_R ? "R" : b == B_SELECT ? "SELECT" : "START";
}
static float button_width(vita2d_pgf *font, int b, float s)
{
    return b < B_L ? 24 * s : vita2d_pgf_text_width(font, s * .65f, button_label(b)) + 10 * s;
}
/* Two parallel lines keep the outlines legible at the Vita's native resolution. */
static void stroke(float x1, float y1, float x2, float y2, float s, unsigned c)
{
    float dx = x2 - x1, dy = y2 - y1, length = sqrtf(dx * dx + dy * dy);
    if (length < .01f) return;
    float ox = -dy / length * s * .55f, oy = dx / length * s * .55f;
    vita2d_draw_line(x1 + ox, y1 + oy, x2 + ox, y2 + oy, c);
    vita2d_draw_line(x1 - ox, y1 - oy, x2 - ox, y2 - oy, c);
}
static void button(vita2d_pgf *font, int b, float x, float y, float s, unsigned neutral)
{
    float h = 18 * s, w = button_width(font, b, s), cx = x + w * .5f, cy = y - h * .5f;
    float r = h * .4f;
    unsigned c = b == B_CROSS ? RGBA8(100,175,255,255) : b == B_CIRCLE ? RGBA8(245,110,110,255) :
                 b == B_SQUARE ? RGBA8(235,135,200,255) : b == B_TRIANGLE ? RGBA8(80,220,170,255) : neutral;
    if (b == B_CROSS) {
        stroke(cx-r, cy-r, cx+r, cy+r, s, c); stroke(cx-r, cy+r, cx+r, cy-r, s, c);
    } else if (b == B_CIRCLE) {
        for (int i = 0; i < 24; i++) {
            float a = i * (6.2831853f / 24), next = (i+1) * (6.2831853f / 24);
            stroke(cx+cosf(a)*r, cy+sinf(a)*r, cx+cosf(next)*r, cy+sinf(next)*r, s, c);
        }
    } else if (b == B_TRIANGLE) {
        stroke(cx, cy-r, cx+r, cy+r, s, c); stroke(cx+r, cy+r, cx-r, cy+r, s, c); stroke(cx-r, cy+r, cx, cy-r, s, c);
    } else if (b == B_SQUARE || b >= B_L) {
        float left = b == B_SQUARE ? cx-r : x+2*s, right = b == B_SQUARE ? cx+r : x+w-2*s;
        stroke(left,cy-r,right,cy-r,s,c); stroke(right,cy-r,right,cy+r,s,c);
        stroke(right,cy+r,left,cy+r,s,c); stroke(left,cy+r,left,cy-r,s,c);
        if (b >= B_L) {
            const char *label = button_label(b);
            float width = vita2d_pgf_text_width(font, s*.65f, label);
            vita2d_pgf_draw_text(font, (int)(cx-width*.5f), (int)(cy+4*s), c, s*.65f, label);
        }
    } else {
        vita2d_draw_rectangle(cx-2*s,cy-r,4*s,2*r,c);
        vita2d_draw_rectangle(cx-r,cy-2*s,2*r,4*s,c);
    }
}
static float layout(vita2d_pgf *font, float x, float y, unsigned color, float s, const char *p, int draw)
{
    float start = x;
    while (*p) {
        size_t n = 0;
        int b = button_at(p, &n);
        if (b >= 0) {
            if (draw) button(font,b,x,y,s,color);
            x += button_width(font,b,s); p += n;
        } else {
            char text[128]; size_t k = 0;
            do { text[k++] = *p++; } while (*p && k < sizeof text-1 && button_at(p,&n) < 0);
            text[k] = 0;
            if (draw) vita2d_pgf_draw_text(font,(int)x,(int)y,color,s,text);
            x += vita2d_pgf_text_width(font,s,text);
        }
    }
    return x-start;
}
void sx_draw_hint(vita2d_pgf *font, float x, float y, unsigned color, float scale, float max_width, const char *hint)
{
    if (!hint || !font || scale <= 0 || max_width <= 0) return;
    float width = layout(font,0,0,color,scale,hint,0);
    if (width > max_width) scale *= max_width / width;
    layout(font,x,y,color,scale,hint,1);
}

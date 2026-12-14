/* edge_remap.h - touch hit-test remap for HUD pill clusters the widescreen renderer moves to the screen edges.
 * The renderer (gxm_vk_draw.cpp, gxm_hud_edge_pills) reports each shifted cluster as 6 floats:
 *   slot (0 prompt-left, 1 prompt-right, 2 dialog Continue, 3 dialog Back), x0, x1, y0, y1 (ORIGINAL rect, NDC of the 16:9 box, y up),
 *   shift (box widths, signed: + = moved right).
 * Touch coordinates here are box-normalised (0..1 across the 16:9 box, y down), UNclamped, so a touch on the screen wing is < 0 or > 1.
 * A touch inside the drawn (shifted) rect is mapped back by the inverse shift. Pure function, also used by the unit self-check. */
#ifndef GR_EDGE_REMAP_H
#define GR_EDGE_REMAP_H
/* returns slot (0..3) when remapped, -1 otherwise */
static inline int gr_edge_remap(const float *pills, int n, float *cx, float *cy) {
    const float pad = 0.015f;
    for (int i = 0; i < n; i++) {
        const float *p = pills + 6 * i;
        float u0 = (p[1] + 1.0f) * 0.5f, u1 = (p[2] + 1.0f) * 0.5f;      /* x0, x1 -> box-normalised */
        float v0 = (1.0f - p[4]) * 0.5f, v1 = (1.0f - p[3]) * 0.5f;      /* y1 (top) .. y0 (bottom) -> v down */
        float sh = p[5];
        if (*cx >= u0 + sh - pad && *cx <= u1 + sh + pad && *cy >= v0 - pad && *cy <= v1 + pad) {
            *cx -= sh;
            return (int)p[0];
        }
    }
    return -1;
}
#endif

/* comb_detect_template.c

   Copyright (c) 2003-2026 HandBrake Team
   This file is part of the HandBrake source code
   Homepage: <http://handbrake.fr/>.
   It may be used under the terms of the GNU General Public License v2.
   For full terms see the file COPYING file or visit http://www.gnu.org/licenses/gpl-2.0.html
 */

#if BIT_DEPTH > 8
#   define pixel  uint16_t
#   define FUNC(name) name##_##16
#else
#   define pixel  uint8_t
#   define FUNC(name) name##_##8
#endif

#if defined(__aarch64__)
    #include <arm_neon.h>
#endif
static inline void FUNC(draw_mask_box)(hb_filter_private_t *pv)
{
    const int x = pv->mask_box_x;
    const int y = pv->mask_box_y;
    const int box_width = pv->block_width;
    const int box_height = pv->block_height;

    int stride;
    uint8_t *mskp;

    if (pv->mode & MODE_FILTER)
    {
        mskp   = pv->mask_filtered->plane[0].data;
        stride = pv->mask_filtered->plane[0].stride;
    }
    else
    {
        mskp   = pv->mask->plane[0].data;
        stride = pv->mask->plane[0].stride;
    }

    for (int block_x = 0; block_x < box_width; block_x++)
    {
        mskp[ y               * stride + x + block_x] = 128;
        mskp[(y + box_height) * stride + x + block_x] = 128;
    }

    for (int block_y = 0; block_y < box_height; block_y++)
    {
        mskp[stride * (y + block_y) + x            ] = 128;
        mskp[stride * (y + block_y) + x + box_width] = 128;
    }
}

static inline void FUNC(apply_mask_line)(pixel *srcp,
                                         const uint8_t *mskp,
                                         const int width,
                                         const int max,
                                         const int half)
{
    for (int x = 0; x < width; x++)
    {
        if (mskp[x] == 1)
        {
            srcp[x] = max;
        }
        else if (mskp[x] == 128)
        {
            srcp[x] = half;
        }
    }
}

static void FUNC(apply_mask)(hb_filter_private_t *pv, hb_buffer_t *b)
{
    // Draw boxes
    FUNC(draw_mask_box)(pv);

    const hb_buffer_t *m;
    const int max = pv->max_value;
    const int half = pv->half_value;

    if (pv->mode & MODE_FILTER)
    {
        m = pv->mask_filtered;
    }
    else
    {
        m = pv->mask;
    }

    for (int pp = 0; pp < 3; pp++)
    {
        pixel *dstp = (pixel *)b->plane[pp].data;
        const int dstp_stride = b->plane[pp].stride / pv->bps;
        const int width  = m->plane[pp].width;
        const int height = m->plane[pp].height;

        if (!(pv->mode & MODE_COMPOSITE))
        {
            if (pp == 0)
            {
                memset(dstp, 0, b->plane[pp].size);
            }
            else
            {
                if (pv->depth == 8)
                {
                    memset(dstp, half, b->plane[pp].size);
                }
                else
                {
                    for (int i = 0; i < b->plane[pp].size / pv->bps; i++)
                    {
                        dstp[i] = half;
                    }
                }
            }
        }

        if (pp == 0)
        {
            const uint8_t *mskp = m->plane[0].data;
            const int mskp_stride = m->plane[0].stride;

            for (int yy = 0; yy < height; yy++)
            {
                FUNC(apply_mask_line)(dstp, mskp, width, max, half);

                dstp += dstp_stride;
                mskp += mskp_stride;
            }
        }
    }
}

#if defined(__aarch64__)
static inline float32x4_t FUNC(load_gamma4)(const float *lut, const pixel *source)
{
    return (float32x4_t){lut[source[0]], lut[source[1]], lut[source[2]], lut[source[3]]};
}

#if BIT_DEPTH <= 8
static inline uint8x16x4_t FUNC(load_table64)(const uint8_t *table)
{
    uint8x16x4_t result;
    result.val[0] = vld1q_u8(table);
    result.val[1] = vld1q_u8(table + 16);
    result.val[2] = vld1q_u8(table + 32);
    result.val[3] = vld1q_u8(table + 48);
    return result;
}

// Full gamma comb test for four adjacent pixels, same operations as the
// rolling-window path below.
static inline void FUNC(detect_gamma_group4)(const hb_filter_private_t *pv,
                                             const pixel *prev, const pixel *cur,
                                             const pixel *next, uint8_t *mask,
                                             const int stride_prev, const int stride_cur,
                                             const int stride_next)
{
    const float *lut = pv->gamma_lut;
    const float mthresh = pv->gamma_motion_threshold;
    const float athresh = pv->gamma_spatial_threshold;
    const float32x4_t v_athresh = vdupq_n_f32(athresh);
    const float32x4_t v_athresh_neg = vdupq_n_f32(-athresh);
    const float32x4_t v_mthresh = vdupq_n_f32(mthresh);
    const float32x4_t v_athresh6 = vdupq_n_f32(pv->gamma_spatial_threshold6);
    const float32x4_t v_four = vdupq_n_f32(4.0f);
    const float32x4_t v_three = vdupq_n_f32(3.0f);
    const uint32x4_t v_one = vdupq_n_u32(1);
    const uint32x4_t v_exhaustive_check = vdupq_n_u32(pv->force_exaustive_check);

    float32x4_t cur_vec = FUNC(load_gamma4)(lut, cur);
    float32x4_t cur_up1_vec = FUNC(load_gamma4)(lut, cur - stride_cur);
    float32x4_t cur_down1_vec = FUNC(load_gamma4)(lut, cur + stride_cur);

    float32x4_t up_diff1 = vsubq_f32(cur_vec, cur_up1_vec);
    float32x4_t down_diff1 = vsubq_f32(cur_vec, cur_down1_vec);

    uint32x4_t cond1 = vcgtq_f32(up_diff1, v_athresh);
    uint32x4_t cond2 = vcgtq_f32(down_diff1, v_athresh);
    uint32x4_t cond3 = vcltq_f32(up_diff1, v_athresh_neg);
    uint32x4_t cond4 = vcltq_f32(down_diff1, v_athresh_neg);

    uint32x4_t condition = vorrq_u32(vandq_u32(cond1, cond2), vandq_u32(cond3, cond4));
    if (vmaxvq_u32(condition) == 0)
    {
        return;
    }

    uint32x4_t motion;
    if (mthresh > 0)
    {
        float32x4_t prev_vec = FUNC(load_gamma4)(lut, prev);
        float32x4_t prev_up_1_vec = FUNC(load_gamma4)(lut, prev - stride_prev);
        float32x4_t prev_down_1_vec = FUNC(load_gamma4)(lut, prev + stride_prev);
        float32x4_t next_vec = FUNC(load_gamma4)(lut, next);
        float32x4_t next_up_1_vec = FUNC(load_gamma4)(lut, next - stride_next);
        float32x4_t next_down_1_vec = FUNC(load_gamma4)(lut, next + stride_next);

        float32x4_t abs_diff1 = vabsq_f32(vsubq_f32(prev_vec, cur_vec));
        float32x4_t abs_diff2 = vabsq_f32(vsubq_f32(cur_up1_vec, next_up_1_vec));
        float32x4_t abs_diff3 = vabsq_f32(vsubq_f32(cur_down1_vec, next_down_1_vec));

        uint32x4_t motion_cond1 = vcgtq_f32(abs_diff1, v_mthresh);
        uint32x4_t motion_cond2 = vcgtq_f32(abs_diff2, v_mthresh);
        uint32x4_t motion_cond3 = vcgtq_f32(abs_diff3, v_mthresh);
        motion = vandq_u32(vandq_u32(motion_cond1, motion_cond2), motion_cond3);

        float32x4_t abs_diff4 = vabsq_f32(vsubq_f32(next_vec, cur_vec));
        float32x4_t abs_diff5 = vabsq_f32(vsubq_f32(prev_up_1_vec, cur_up1_vec));
        float32x4_t abs_diff6 = vabsq_f32(vsubq_f32(prev_down_1_vec, cur_down1_vec));

        uint32x4_t motion_cond4 = vcgtq_f32(abs_diff4, v_mthresh);
        uint32x4_t motion_cond5 = vcgtq_f32(abs_diff5, v_mthresh);
        uint32x4_t motion_cond6 = vcgtq_f32(abs_diff6, v_mthresh);
        uint32x4_t motion1 = vandq_u32(vandq_u32(motion_cond4, motion_cond5), motion_cond6);
        motion = vorrq_u32(motion, motion1);
    }
    else
    {
        motion = vdupq_n_u32(1);
    }

    uint32x4_t motion_check = vorrq_u32(motion, v_exhaustive_check);
    motion_check = vcgtq_u32(motion_check, vdupq_n_u32(0));

    if (vmaxvq_u32(vandq_u32(motion_check, condition)) > 0)
    {
        float32x4_t cur_up2_vec = FUNC(load_gamma4)(lut, cur - 2 * stride_cur);
        float32x4_t cur_down2_vec = FUNC(load_gamma4)(lut, cur + 2 * stride_cur);
        float32x4_t combing1 = vabsq_f32(vsubq_f32(vaddq_f32(vaddq_f32(cur_up2_vec, vmulq_f32(cur_vec, v_four)),cur_down2_vec), vmulq_f32(vaddq_f32(cur_up1_vec, cur_down1_vec), v_three)));

        uint32x4_t combing_cond = vcgtq_f32(combing1, v_athresh6);
        uint32x4_t mask_vec = vandq_u32(combing_cond, motion_check);
        mask_vec = vandq_u32(mask_vec, condition);
        mask_vec = vandq_u32(mask_vec, v_one);

        uint32_t mask32[4];
        vst1q_u32(mask32, mask_vec);
        mask[0] = mask32[0];
        mask[1] = mask32[1];
        mask[2] = mask32[2];
        mask[3] = mask32[3];
    }
}

// Row-major gamma comb detection over columns [0, width8). Sixteen pixels at
// a time, the spatial test is first evaluated on raw 8-bit values with
// per-value thresholds derived from the gamma LUT; only four-pixel groups
// that can pass it run the full float test above.
static void FUNC(detect_gamma_prefiltered_segment)(hb_filter_private_t *pv,
                                                   const int segment_start,
                                                   const int segment_stop,
                                                   const int width8)
{
    const int stride_prev = pv->ref[0]->plane[0].stride;
    const int stride_cur  = pv->ref[1]->plane[0].stride;
    const int stride_next = pv->ref[2]->plane[0].stride;
    const int mask_stride = pv->mask->plane[0].stride;

    const uint8x16x4_t below0 = FUNC(load_table64)(pv->gamma_spatial_below);
    const uint8x16x4_t below1 = FUNC(load_table64)(pv->gamma_spatial_below + 64);
    const uint8x16x4_t below2 = FUNC(load_table64)(pv->gamma_spatial_below + 128);
    const uint8x16x4_t below3 = FUNC(load_table64)(pv->gamma_spatial_below + 192);
    const uint8x16x4_t above0 = FUNC(load_table64)(pv->gamma_spatial_above);
    const uint8x16x4_t above1 = FUNC(load_table64)(pv->gamma_spatial_above + 64);
    const uint8x16x4_t above2 = FUNC(load_table64)(pv->gamma_spatial_above + 128);
    const uint8x16x4_t above3 = FUNC(load_table64)(pv->gamma_spatial_above + 192);
    const uint8x16_t v64 = vdupq_n_u8(64);

    for (int y = segment_start; y < segment_stop; y++)
    {
        const pixel *const prev_row = (const pixel *)pv->ref[0]->plane[0].data + y * stride_prev;
        const pixel *const cur_row  = (const pixel *)pv->ref[1]->plane[0].data + y * stride_cur;
        const pixel *const next_row = (const pixel *)pv->ref[2]->plane[0].data + y * stride_next;
        uint8_t *const mask_row = &pv->mask->plane[0].data[y * mask_stride];

        int x = 0;
        for (; x + 16 <= width8; x += 16)
        {
            const pixel *const cur = cur_row + x;
            const uint8x16_t c = vld1q_u8(cur);
            const uint8x16_t u = vld1q_u8(cur - stride_cur);
            const uint8x16_t d = vld1q_u8(cur + stride_cur);

            const uint8x16_t i1 = vsubq_u8(c, v64);
            const uint8x16_t i2 = vsubq_u8(i1, v64);
            const uint8x16_t i3 = vsubq_u8(i2, v64);

            uint8x16_t below = vqtbl4q_u8(below0, c);
            below = vqtbx4q_u8(below, below1, i1);
            below = vqtbx4q_u8(below, below2, i2);
            below = vqtbx4q_u8(below, below3, i3);
            uint8x16_t above = vqtbl4q_u8(above0, c);
            above = vqtbx4q_u8(above, above1, i1);
            above = vqtbx4q_u8(above, above2, i2);
            above = vqtbx4q_u8(above, above3, i3);

            const uint8x16_t peak = vandq_u8(vcltq_u8(u, below), vcltq_u8(d, below));
            const uint8x16_t trough = vandq_u8(vcgtq_u8(u, above), vcgtq_u8(d, above));
            const uint32x4_t groups = vreinterpretq_u32_u8(vorrq_u8(peak, trough));
            if (vmaxvq_u32(groups) == 0)
            {
                continue;
            }

            uint32_t group_bits[4];
            vst1q_u32(group_bits, groups);
            for (int k = 0; k < 4; k++)
            {
                if (group_bits[k])
                {
                    const int xx = x + 4 * k;
                    FUNC(detect_gamma_group4)(pv, prev_row + xx, cur_row + xx,
                                              next_row + xx, mask_row + xx,
                                              stride_prev, stride_cur, stride_next);
                }
            }
        }
        for (; x < width8; x += 4)
        {
            FUNC(detect_gamma_group4)(pv, prev_row + x, cur_row + x,
                                      next_row + x, mask_row + x,
                                      stride_prev, stride_cur, stride_next);
        }
    }
}
#endif

static void FUNC(detect_gamma_combed_segment)(hb_filter_private_t *pv,
                                              int segment_start, int segment_stop)
{
    enum { GAMMA_WINDOWS = 2 };
    // A mishmash of various comb detection tricks
    // picked up from neuron2's Decomb plugin for
    // AviSynth and tritical's IsCombedT and
    // IsCombedTIVTC plugins.

    // Comb scoring algorithm
    const float mthresh  = pv->gamma_motion_threshold;
    const float athresh  = pv->gamma_spatial_threshold;
    const float athresh6 = pv->gamma_spatial_threshold6;

    // One pass for Y
    const int stride_prev  = pv->ref[0]->plane[0].stride / pv->bps;
    const int stride_cur   = pv->ref[1]->plane[0].stride / pv->bps;
    const int stride_next  = pv->ref[2]->plane[0].stride / pv->bps;
    const int width   = pv->ref[0]->plane[0].width;
    const int height  = pv->ref[0]->plane[0].height;
    const int mask_stride = pv->mask->plane[0].stride;

    // Comb detection has to start at y = 2 and end at
    // y = height - 2, because it needs to examine
    // 2 pixels above and 2 below the current pixel.
    if (segment_start < 2)
    {
        segment_start = 2;
    }
    if (segment_stop > height - 2)
    {
        segment_stop = height - 2;
    }
    if (segment_start >= segment_stop)
    {
        return;
    }

    // These are just to make the buffer locations easier to read.
    const int up_1_prev    = -1 * stride_prev;
    const int down_1_prev  =      stride_prev;

    const int up_2    = -2 * stride_cur;
    const int up_1    = -1 * stride_cur;
    const int down_1  =      stride_cur;
    const int down_2  =  2 * stride_cur;

    const int up_1_next    = -1 * stride_next;
    const int down_1_next =       stride_next;


    for (int y = segment_start; y < segment_stop; y++)
    {
        memset(&pv->mask->plane[0].data[y * mask_stride], 0, mask_stride);
    }
    int tail_start = 0;
    const float32x4_t v_athresh = vdupq_n_f32(athresh);
    const float32x4_t v_athresh_neg = vdupq_n_f32(-athresh);
    const float32x4_t v_mthresh = vdupq_n_f32(mthresh);
    const float32x4_t v_athresh6 = vdupq_n_f32(athresh6);
    const float32x4_t v_four = vdupq_n_f32(4.0f);
    const float32x4_t v_three = vdupq_n_f32(3.0f);
    const uint32x4_t v_one = vdupq_n_u32(1);
    const uint32x4_t v_exhaustive_check = vdupq_n_u32(pv->force_exaustive_check);

#if BIT_DEPTH <= 8
    if (pv->gamma_prefilter)
    {
        tail_start = width & ~(4 * GAMMA_WINDOWS - 1);
        FUNC(detect_gamma_prefiltered_segment)(pv, segment_start, segment_stop, tail_start);
    }
#endif

    // Each SIMD vector spans four adjacent columns; process two windows side by side.
    for (; tail_start <= width - 4 * GAMMA_WINDOWS; tail_start += 4 * GAMMA_WINDOWS)
    {
        float32x4_t up2_rows[GAMMA_WINDOWS], up1_rows[GAMMA_WINDOWS];
        float32x4_t center_rows[GAMMA_WINDOWS], down1_rows[GAMMA_WINDOWS];
        const pixel *bottom_rows[GAMMA_WINDOWS], *prev_rows[GAMMA_WINDOWS], *next_rows[GAMMA_WINDOWS];
        uint8_t *mask_rows[GAMMA_WINDOWS];
        float32x4_t prev_center_rows[GAMMA_WINDOWS], prev_down_rows[GAMMA_WINDOWS];
        float32x4_t next_center_rows[GAMMA_WINDOWS], next_down_rows[GAMMA_WINDOWS];
        int temporal_rows[GAMMA_WINDOWS];

        // Seed each window's rolling current-frame rows and invalidate its temporal cache.
        for (int group = 0; group < GAMMA_WINDOWS; group++)
        {
            int column = tail_start + group * 4;
            const pixel *source = (const pixel *)pv->ref[1]->plane[0].data +
                                  (segment_start - 2) * stride_cur + column;
            up2_rows[group] = FUNC(load_gamma4)(pv->gamma_lut, source);
            up1_rows[group] = FUNC(load_gamma4)(pv->gamma_lut, source + stride_cur);
            center_rows[group] = FUNC(load_gamma4)(pv->gamma_lut, source + 2 * stride_cur);
            down1_rows[group] = FUNC(load_gamma4)(pv->gamma_lut, source + 3 * stride_cur);
            bottom_rows[group] = source + 4 * stride_cur;
            prev_rows[group] = (const pixel *)pv->ref[0]->plane[0].data + segment_start * stride_prev + column;
            next_rows[group] = (const pixel *)pv->ref[2]->plane[0].data + segment_start * stride_next + column;
            mask_rows[group] = &pv->mask->plane[0].data[segment_start * mask_stride + column];
            temporal_rows[group] = -3;
        }

        // Walk down the segment, reusing the spatial rows for each window.
        for (int y = segment_start; y < segment_stop; y++)
        {
            for (int group = 0; group < GAMMA_WINDOWS; group++)
            {
                float32x4_t cur_up2_vec = up2_rows[group];
                float32x4_t cur_up1_vec = up1_rows[group];
                float32x4_t cur_vec = center_rows[group];
                float32x4_t cur_down1_vec = down1_rows[group];
                const pixel *bottom = bottom_rows[group];
                const pixel *prev = prev_rows[group];
                const pixel *next = next_rows[group];
                uint8_t *mask = mask_rows[group];
                float32x4_t prev_up_cache, prev_cache, prev_down_cache;
                float32x4_t next_up_cache, next_cache, next_down_cache;
                int temporal_y = temporal_rows[group];
                float32x4_t cur_down2_vec = FUNC(load_gamma4)(pv->gamma_lut, bottom);
                uint32_t mask32[4];
                uint32x4_t mask_vec = vdupq_n_u32(0);

                float32x4_t up_diff1 = vsubq_f32(cur_vec, cur_up1_vec);
                float32x4_t down_diff1 = vsubq_f32(cur_vec, cur_down1_vec);

                uint32x4_t cond1 = vcgtq_f32(up_diff1, v_athresh);
                uint32x4_t cond2 = vcgtq_f32(down_diff1, v_athresh);
                uint32x4_t cond3 = vcltq_f32(up_diff1, v_athresh_neg);
                uint32x4_t cond4 = vcltq_f32(down_diff1, v_athresh_neg);

                uint32x4_t condition1 = vandq_u32(cond1, cond2);
                uint32x4_t condition2 = vandq_u32(cond3, cond4);
                uint32x4_t condition = vorrq_u32(condition1, condition2);

                if(vmaxvq_u32(condition) > 0)
                {
                    uint32x4_t motion = vdupq_n_u32(0);
                    uint32x4_t motion1 = vdupq_n_u32(0);
                    if (mthresh > 0)
                    {
                        // Load temporal rows only when a spatial candidate needs motion checking.
                        // Consecutive checks reuse cached center/down rows as up/center;
                        // after a skipped row, reload up/center before loading the new down rows.
                        if (temporal_y + 1 == y)
                        {
                            prev_up_cache = prev_center_rows[group];
                            prev_cache = prev_down_rows[group];
                            next_up_cache = next_center_rows[group];
                            next_cache = next_down_rows[group];
                        }
                        else
                        {
                            prev_up_cache = FUNC(load_gamma4)(pv->gamma_lut, prev + up_1_prev);
                            prev_cache = FUNC(load_gamma4)(pv->gamma_lut, prev);
                            next_up_cache = FUNC(load_gamma4)(pv->gamma_lut, next + up_1_next);
                            next_cache = FUNC(load_gamma4)(pv->gamma_lut, next);
                        }
                        prev_down_cache = FUNC(load_gamma4)(pv->gamma_lut, prev + down_1_prev);
                        next_down_cache = FUNC(load_gamma4)(pv->gamma_lut, next + down_1_next);
                        temporal_y = y;
                        prev_center_rows[group] = prev_cache;
                        prev_down_rows[group] = prev_down_cache;
                        next_center_rows[group] = next_cache;
                        next_down_rows[group] = next_down_cache;
                        temporal_rows[group] = temporal_y;
                        float32x4_t prev_vec = prev_cache;
                        float32x4_t next_vec = next_cache;
                        float32x4_t next_up_1_vec = next_up_cache;
                        float32x4_t next_down_1_vec = next_down_cache;
                        float32x4_t prev_up_1_vec = prev_up_cache;
                        float32x4_t prev_down_1_vec = prev_down_cache;
                        float32x4_t abs_diff1 = vabsq_f32(vsubq_f32(prev_vec, cur_vec));
                        float32x4_t abs_diff2 = vabsq_f32(vsubq_f32(cur_up1_vec, next_up_1_vec));
                        float32x4_t abs_diff3 = vabsq_f32(vsubq_f32(cur_down1_vec,next_down_1_vec));

                        uint32x4_t motion_cond1 = vcgtq_f32(abs_diff1, v_mthresh);
                        uint32x4_t motion_cond2 = vcgtq_f32(abs_diff2, v_mthresh);
                        uint32x4_t motion_cond3 = vcgtq_f32(abs_diff3, v_mthresh);

                        motion = vandq_u32(vandq_u32(motion_cond1, motion_cond2), motion_cond3);

                        float32x4_t abs_diff4 = vabsq_f32(vsubq_f32(next_vec, cur_vec));
                        float32x4_t abs_diff5 = vabsq_f32(vsubq_f32(prev_up_1_vec, cur_up1_vec));
                        float32x4_t abs_diff6 = vabsq_f32(vsubq_f32(prev_down_1_vec, cur_down1_vec));

                        uint32x4_t motion_cond4 = vcgtq_f32(abs_diff4, v_mthresh);
                        uint32x4_t motion_cond5 = vcgtq_f32(abs_diff5, v_mthresh);
                        uint32x4_t motion_cond6 = vcgtq_f32(abs_diff6, v_mthresh);
                        motion1 = vandq_u32(vandq_u32(motion_cond4, motion_cond5), motion_cond6);
                        motion = vorrq_u32(motion, motion1);
                    }
                    else
                    {
                        motion = vdupq_n_u32(1);
                    }

                    uint32x4_t motion_check = vorrq_u32(motion, v_exhaustive_check);
                    motion_check = vcgtq_u32(motion_check, mask_vec);

                    if (vmaxvq_u32(vandq_u32(motion_check, condition)) > 0)
                    {
                        float32x4_t combing1 = vabsq_f32(vsubq_f32(vaddq_f32(vaddq_f32(cur_up2_vec, vmulq_f32(cur_vec, v_four)),cur_down2_vec), vmulq_f32(vaddq_f32(cur_up1_vec, cur_down1_vec), v_three)));

                        uint32x4_t combing_cond = vcgtq_f32(combing1, v_athresh6);
                        mask_vec = vandq_u32(combing_cond, motion_check);
                        mask_vec = vandq_u32(mask_vec, condition);
                        mask_vec = vandq_u32(mask_vec, v_one);

                        vst1q_u32(mask32, mask_vec);

                        mask[0] = mask32[0];
                        mask[1] = mask32[1];
                        mask[2] = mask32[2];
                        mask[3] = mask32[3];
                    }
                }
                cur_up2_vec = cur_up1_vec;
                cur_up1_vec = cur_vec;
                cur_vec = cur_down1_vec;
                cur_down1_vec = cur_down2_vec;
                if (y + 1 < segment_stop)
                {
                    bottom += stride_cur;
                    prev += stride_prev;
                    next += stride_next;
                    mask += mask_stride;
                }
                up2_rows[group] = cur_up2_vec;
                up1_rows[group] = cur_up1_vec;
                center_rows[group] = cur_vec;
                down1_rows[group] = cur_down1_vec;
                bottom_rows[group] = bottom;
                prev_rows[group] = prev;
                next_rows[group] = next;
                mask_rows[group] = mask;
            }
        }
    }

    // Handle columns left over from the batches of eight pixels.
    for (int y = segment_start; tail_start < width && y < segment_stop; y++)
    {
        const pixel *const prev_row = &((const pixel *)pv->ref[0]->plane[0].data)[y * stride_prev];
        const pixel *const cur_row = &((const pixel *)pv->ref[1]->plane[0].data)[y * stride_cur];
        const pixel *const next_row = &((const pixel *)pv->ref[2]->plane[0].data)[y * stride_next];
        uint8_t *const mask_row = &pv->mask->plane[0].data[y * mask_stride];
        int x = tail_start;
        for (; x < width; x++)
        {
            const pixel *const prev = prev_row + x;
            const pixel *const cur = cur_row + x;
            const pixel *const next = next_row + x;
            uint8_t *const mask = mask_row + x;
            const float up_diff = pv->gamma_lut[cur[0]] - pv->gamma_lut[cur[up_1]];
            const float down_diff = pv->gamma_lut[cur[0]] - pv->gamma_lut[cur[down_1]];
            if ((up_diff > athresh && down_diff > athresh) ||
                (up_diff < -athresh && down_diff < -athresh))
            {
                int motion = 0;
                if (mthresh > 0)
                {
                    if (fabs(pv->gamma_lut[prev[0]] - pv->gamma_lut[cur[0]] ) > mthresh &&
                        fabs(pv->gamma_lut[cur[up_1]] - pv->gamma_lut[next[up_1_next]] ) > mthresh &&
                        fabs(pv->gamma_lut[cur[down_1]] - pv->gamma_lut[next[down_1_next]]) > mthresh)
                    {
                        motion++;
                    }
                    if (fabs(pv->gamma_lut[next[0]] - pv->gamma_lut[cur[0]] ) > mthresh &&
                        fabs(pv->gamma_lut[prev[up_1_prev]] - pv->gamma_lut[cur[up_1]] ) > mthresh &&
                        fabs(pv->gamma_lut[prev[down_1_prev]] - pv->gamma_lut[cur[down_1]]) > mthresh)
                    {
                        motion++;
                    }
                }
                else
                {
                    motion = 1;
                }
                if (motion || pv->force_exaustive_check)
                {
                    float combing = fabs(pv->gamma_lut[cur[up_2]] +
                                         (4 * pv->gamma_lut[cur[0]]) +
                                         pv->gamma_lut[cur[down_2]] -
                                         (3 * (pv->gamma_lut[cur[up_1]] +
                                               pv->gamma_lut[cur[down_1]])));
                    if (combing > athresh6)
                    {
                        mask[0] = 1;
                    }
                }
            }
        }
    }
}
#else
static void FUNC(detect_gamma_combed_segment)(hb_filter_private_t *pv,
                                              int segment_start, int segment_stop)
{
    // A mishmash of various comb detection tricks
    // picked up from neuron2's Decomb plugin for
    // AviSynth and tritical's IsCombedT and
    // IsCombedTIVTC plugins.

    // Comb scoring algorithm
    const float mthresh  = pv->gamma_motion_threshold;
    const float athresh  = pv->gamma_spatial_threshold;
    const float athresh6 = pv->gamma_spatial_threshold6;

    // One pass for Y
    const int stride_prev  = pv->ref[0]->plane[0].stride / pv->bps;
    const int stride_cur   = pv->ref[1]->plane[0].stride / pv->bps;
    const int stride_next  = pv->ref[2]->plane[0].stride / pv->bps;
    const int width   = pv->ref[0]->plane[0].width;
    const int height  = pv->ref[0]->plane[0].height;
    const int mask_stride = pv->mask->plane[0].stride;

    // Comb detection has to start at y = 2 and end at
    // y = height - 2, because it needs to examine
    // 2 pixels above and 2 below the current pixel.
    if (segment_start < 2)
    {
        segment_start = 2;
    }
    if (segment_stop > height - 2)
    {
        segment_stop = height - 2;
    }

    // These are just to make the buffer locations easier to read.
    const int up_1_prev    = -1 * stride_prev;
    const int down_1_prev  =      stride_prev;

    const int up_2    = -2 * stride_cur;
    const int up_1    = -1 * stride_cur;
    const int down_1  =      stride_cur;
    const int down_2  =  2 * stride_cur;

    const int up_1_next    = -1 * stride_next;
    const int down_1_next =       stride_next;

    for (int y = segment_start; y < segment_stop; y++)
    {
        // We need to examine a column of 5 pixels
        // in the prev, cur, and next frames.
        const pixel *prev = &((const pixel *)pv->ref[0]->plane[0].data)[y * stride_prev];
        const pixel *cur  = &((const pixel *)pv->ref[1]->plane[0].data)[y * stride_cur];
        const pixel *next = &((const pixel *)pv->ref[2]->plane[0].data)[y * stride_next];
        uint8_t *mask = &pv->mask->plane[0].data[y * mask_stride];

        memset(mask, 0, mask_stride);

        for (int x = 0; x < width; x++)
        {
            const float up_diff    = pv->gamma_lut[cur[0]] - pv->gamma_lut[cur[up_1]];
            const float down_diff  = pv->gamma_lut[cur[0]] - pv->gamma_lut[cur[down_1]];

            if ((up_diff >  athresh && down_diff >  athresh) ||
                (up_diff < -athresh && down_diff < -athresh))
            {
                // The pixel above and below are different,
                // and they change in the same "direction" too.
                int motion = 0;
                if (mthresh > 0)
                {
                    // Make sure there's sufficient motion between frame t-1 to frame t+1.
                    if (fabs(pv->gamma_lut[prev[0]]     - pv->gamma_lut[cur[0]]           ) > mthresh &&
                        fabs(pv->gamma_lut[cur[up_1]]   - pv->gamma_lut[next[up_1_next]]  ) > mthresh &&
                        fabs(pv->gamma_lut[cur[down_1]] - pv->gamma_lut[next[down_1_next]]) > mthresh)
                    {
                        motion++;
                    }
                    if (fabs(pv->gamma_lut[next[0]]           - pv->gamma_lut[cur[0]]     ) > mthresh &&
                        fabs(pv->gamma_lut[prev[up_1_prev]]   - pv->gamma_lut[cur[up_1]]  ) > mthresh &&
                        fabs(pv->gamma_lut[prev[down_1_prev]] - pv->gamma_lut[cur[down_1]]) > mthresh)
                    {
                        motion++;
                    }
                }
                else
                {
                    // User doesn't want to check for motion,
                    // so move on to the spatial check.
                    motion = 1;
                }

                if (motion || pv->force_exaustive_check)
                {
                    // Tritical's noise-resistant combing scorer.
                    // The check is done on a bob+blur convolution.
                    float combing = fabs(pv->gamma_lut[cur[up_2]] +
                                         (4 * pv->gamma_lut[cur[0]]) +
                                         pv->gamma_lut[cur[down_2]] -
                                         (3 * (pv->gamma_lut[cur[up_1]] +
                                               pv->gamma_lut[cur[down_1]])));
                    // If the frame is sufficiently combed,
                    // then mark it down on the mask as 1.
                    if (combing > athresh6)
                    {
                        mask[0] = 1;
                    }
                }
            }

            cur++;
            prev++;
            next++;
            mask++;
        }
    }
}
#endif

#if defined (__aarch64__) && !defined(__APPLE__)
#if BIT_DEPTH > 8
static void FUNC(detect_combed_segment)(hb_filter_private_t *pv,
                                        int segment_start, int segment_stop)
{
    // A mishmash of various comb detection tricks
    // picked up from neuron2's Decomb plugin for
    // AviSynth and tritical's IsCombedT and
    // IsCombedTIVTC plugins.

    // Comb scoring algorithm
    const int spatial_metric  = pv->spatial_metric;
    const int mthresh         = pv->motion_threshold;
    const int athresh         = pv->spatial_threshold;
    const int athresh_squared = pv->spatial_threshold_squared;
    const int athresh6        = pv->spatial_threshold6;

    // One pass for Y
    const int stride_prev  = pv->ref[0]->plane[0].stride / pv->bps;
    const int stride_cur   = pv->ref[1]->plane[0].stride / pv->bps;
    const int stride_next  = pv->ref[2]->plane[0].stride / pv->bps;
    const int width   = pv->ref[0]->plane[0].width;
    const int height  = pv->ref[0]->plane[0].height;
    const int mask_stride = pv->mask->plane[0].stride;

    // Comb detection has to start at y = 2 and end at
    // y = height - 2, because it needs to examine
    // 2 pixels above and 2 below the current pixel.
    if (segment_start < 2)
    {
        segment_start = 2;
    }
    if (segment_stop > height - 2)
    {
        segment_stop = height - 2;
    }

    // These are just to make the buffer locations easier to read.
    const int up_1_prev    = -1 * stride_prev;
    const int down_1_prev  =      stride_prev;

    const int up_2    = -2 * stride_cur;
    const int up_1    = -1 * stride_cur;
    const int down_1  =      stride_cur;
    const int down_2  =  2 * stride_cur;

    const int up_1_next    = -1 * stride_next;
    const int down_1_next =       stride_next;

    int32x4_t v_athresh = vdupq_n_s32(athresh);
    int32x4_t v_athresh_neg = vdupq_n_s32(-athresh);
    int32x4_t v_mthresh = vdupq_n_s32(mthresh);
    int32x4_t v_athresh6 = vdupq_n_s32(athresh6);
    int32x4_t v_athresh_squared = vdupq_n_s32(athresh_squared);
    int32x4_t v_four = vdupq_n_s32(4);
    int32x4_t v_three = vdupq_n_s32(3);
    uint32x4_t v_one = vdupq_n_u32(1);
    int32x4_t v_c32detect_min = vdupq_n_s32(pv->comb32detect_min);
    int32x4_t v_c32detect_max = vdupq_n_s32(pv->comb32detect_max);
    uint32x4_t v_exhaustive_check = vdupq_n_u32(pv->force_exaustive_check);

    for (int y = segment_start; y < segment_stop; y++)
    {
        // We need to examine a column of 5 pixels
        // in the prev, cur, and next frames.
        const pixel *prev = &((const pixel *)pv->ref[0]->plane[0].data)[y * stride_prev];
        const pixel *cur  = &((const pixel *)pv->ref[1]->plane[0].data)[y * stride_cur];
        const pixel *next = &((const pixel *)pv->ref[2]->plane[0].data)[y * stride_next];
        uint8_t *mask = &pv->mask->plane[0].data[y * mask_stride];

        memset(mask, 0, mask_stride);
        uint32_t mask32[4];
        for (int x = 0; x < width; x+=4)
        {
            uint32x4_t mask_vec = vdupq_n_u32(0);

            int32x4_t cur_vec = vreinterpretq_s32_u32(vmovl_u16(vld1_u16(cur)));
            int32x4_t cur_up1_vec = vreinterpretq_s32_u32(vmovl_u16(vld1_u16(cur + up_1)));
            int32x4_t cur_down1_vec = vreinterpretq_s32_u32(vmovl_u16(vld1_u16(cur + down_1)));

            int32x4_t up_diff_vec = vsubq_s32(cur_vec, cur_up1_vec);
            int32x4_t down_diff_vec = vsubq_s32(cur_vec, cur_down1_vec);

            uint32x4_t cond1 = vcgtq_s32(up_diff_vec, v_athresh);
            uint32x4_t cond2 = vcgtq_s32(down_diff_vec, v_athresh);
            uint32x4_t cond3 = vcltq_s32(up_diff_vec, v_athresh_neg);
            uint32x4_t cond4 = vcltq_s32(down_diff_vec, v_athresh_neg);

            uint32x4_t condition1 = vandq_u32(cond1, cond2);
            uint32x4_t condition2 = vandq_u32(cond3, cond4);
            uint32x4_t condition = vorrq_u32(condition1, condition2);

            if(vmaxvq_u32(condition) > 0)
            {
                uint32x4_t motion = vdupq_n_u32(0);
                uint32x4_t motion1 = vdupq_n_u32(0);
                if (mthresh > 0)
                {
                    int32x4_t prev_vec = vreinterpretq_s32_u32(vmovl_u16(vld1_u16(prev)));
                    int32x4_t next_up1_vec = vreinterpretq_s32_u32(vmovl_u16(vld1_u16(next + up_1_next)));
                    int32x4_t next_down1_vec = vreinterpretq_s32_u32(vmovl_u16(vld1_u16(next + down_1_next)));
                    int32x4_t abs_diff1 = vabsq_s32(vsubq_s32(prev_vec, cur_vec));
                    int32x4_t abs_diff2 = vabsq_s32(vsubq_s32(cur_up1_vec, next_up1_vec));
                    int32x4_t abs_diff3 = vabsq_s32(vsubq_s32(cur_down1_vec, next_down1_vec));

                    uint32x4_t motion_cond1 = vcgtq_s32(abs_diff1, v_mthresh);
                    uint32x4_t motion_cond2 = vcgtq_s32(abs_diff2, v_mthresh);
                    uint32x4_t motion_cond3 = vcgtq_s32(abs_diff3, v_mthresh);

                    motion = vandq_u32(vandq_u32(motion_cond1, motion_cond2), motion_cond3);

                    int32x4_t next_vec = vreinterpretq_s32_u32(vmovl_u16(vld1_u16(next)));
                    int32x4_t prev_up1_vec = vreinterpretq_s32_u32(vmovl_u16(vld1_u16(prev + up_1_prev)));
                    int32x4_t prev_down1_vec = vreinterpretq_s32_u32(vmovl_u16(vld1_u16(prev + down_1_prev)));
                    int32x4_t abs_diff4 = vabsq_s32(vsubq_s32(next_vec, cur_vec));
                    int32x4_t abs_diff5 = vabsq_s32(vsubq_s32(prev_up1_vec, cur_up1_vec));
                    int32x4_t abs_diff6 = vabsq_s32(vsubq_s32(prev_down1_vec, cur_down1_vec));

                    uint32x4_t motion_cond4 = vcgtq_s32(abs_diff4, v_mthresh);
                    uint32x4_t motion_cond5 = vcgtq_s32(abs_diff5, v_mthresh);
                    uint32x4_t motion_cond6 = vcgtq_s32(abs_diff6, v_mthresh);

                    motion1 = vandq_u32(vandq_u32(motion_cond4, motion_cond5), motion_cond6);
                    motion = vorrq_u32(motion, motion1);
                }
                else
                {
                    motion = vdupq_n_u32(1);
                }
                uint32x4_t motion_check = vorrq_u32(motion, v_exhaustive_check);
                motion_check = vcgtq_u32(motion_check, mask_vec);

                int32x4_t cur_up2_vec = vreinterpretq_s32_u32(vmovl_u16(vld1_u16(cur + up_2)));
                int32x4_t cur_down2_vec = vreinterpretq_s32_u32(vmovl_u16(vld1_u16(cur + down_2)));


                switch(spatial_metric)
                {
                    case 0:
                    {
                        uint32x4_t cond_c32_detect_min = vcltq_s32(vabsq_s32(vsubq_s32(cur_vec, cur_down2_vec)), v_c32detect_min);
                        uint32x4_t cond_c32_detect_max = vcgtq_s32(vabsq_s32(vsubq_s32(cur_vec, cur_down1_vec)), v_c32detect_max);

                        uint32x4_t s_metric_0_vec = vandq_u32(cond_c32_detect_min, cond_c32_detect_max);
                        mask_vec = vandq_u32(s_metric_0_vec, motion_check);
                        mask_vec = vandq_u32(mask_vec, condition);
                        mask_vec = vandq_u32(mask_vec, v_one);

                        vst1q_u32(mask32, mask_vec);

                        mask[0] = mask32[0];
                        mask[1] = mask32[1];
                        mask[2] = mask32[2];
                        mask[3] = mask32[3];
                        break;
                    }
                    case 1:
                    {
                        int32x4_t s_metric_1_diff1 = vsubq_s32(cur_up1_vec, cur_vec);
                        int32x4_t s_metric_1_diff2 = vsubq_s32(cur_down1_vec, cur_vec);
                        int32x4_t s_metric_1_mul = vmulq_s32(s_metric_1_diff1, s_metric_1_diff2);
                        uint32x4_t s_metric_1_vec = vcgtq_s32(s_metric_1_mul, v_athresh_squared);
                        mask_vec = vandq_u32(s_metric_1_vec, motion_check);
                        mask_vec = vandq_u32(mask_vec, condition);
                        mask_vec = vandq_u32(mask_vec, v_one);

                        vst1q_u32(mask32, mask_vec);

                        mask[0] = mask32[0];
                        mask[1] = mask32[1];
                        mask[2] = mask32[2];
                        mask[3] = mask32[3];
                        break;
                    }
                    case 2:
                    {
                        int32x4_t combing1 = vabsq_s32(vsubq_s32(vaddq_s32(vaddq_s32(cur_up2_vec, vmulq_s32(cur_vec, v_four)),cur_down2_vec), vmulq_s32(vaddq_s32(cur_up1_vec, cur_down1_vec), v_three)));
                        uint32x4_t s_metric_2_vec = vcgtq_s32(combing1, v_athresh6);

                        mask_vec = vandq_u32(s_metric_2_vec, motion_check);
                        mask_vec = vandq_u32(mask_vec, condition);
                        mask_vec = vandq_u32(mask_vec, v_one);

                        vst1q_u32(mask32, mask_vec);

                        mask[0] = mask32[0];
                        mask[1] = mask32[1];
                        mask[2] = mask32[2];
                        mask[3] = mask32[3];
                        break;
                    }
                }

            }
            cur+=4;
            prev+=4;
            next+=4;
            mask+=4;
        }
    }
}
#else
static void FUNC(detect_combed_segment)(hb_filter_private_t *pv,
                                        int segment_start, int segment_stop)
{
    // A mishmash of various comb detection tricks
    // picked up from neuron2's Decomb plugin for
    // AviSynth and tritical's IsCombedT and
    // IsCombedTIVTC plugins.

    // Comb scoring algorithm
    const int spatial_metric  = pv->spatial_metric;
    const int mthresh         = pv->motion_threshold;
    const int athresh         = pv->spatial_threshold;
    const int athresh_squared = pv->spatial_threshold_squared;
    const int athresh6        = pv->spatial_threshold6;

    // One pass for Y
    const int stride_prev  = pv->ref[0]->plane[0].stride / pv->bps;
    const int stride_cur   = pv->ref[1]->plane[0].stride / pv->bps;
    const int stride_next  = pv->ref[2]->plane[0].stride / pv->bps;
    const int width   = pv->ref[0]->plane[0].width;
    const int height  = pv->ref[0]->plane[0].height;
    const int mask_stride = pv->mask->plane[0].stride;

    // Comb detection has to start at y = 2 and end at
    // y = height - 2, because it needs to examine
    // 2 pixels above and 2 below the current pixel.
    if (segment_start < 2)
    {
        segment_start = 2;
    }
    if (segment_stop > height - 2)
    {
        segment_stop = height - 2;
    }

    // These are just to make the buffer locations easier to read.
    const int up_1_prev    = -1 * stride_prev;
    const int down_1_prev  =      stride_prev;

    const int up_2    = -2 * stride_cur;
    const int up_1    = -1 * stride_cur;
    const int down_1  =      stride_cur;
    const int down_2  =  2 * stride_cur;

    const int up_1_next    = -1 * stride_next;
    const int down_1_next =       stride_next;

    int16x8_t v_athresh = vdupq_n_s16(athresh);
    int16x8_t v_athresh_neg = vdupq_n_s16(-athresh);
    int16x8_t v_mthresh = vdupq_n_s16(mthresh);
    int16x8_t v_athresh6 = vdupq_n_s16(athresh6);
    int16x8_t v_athresh_squared = vdupq_n_s16(athresh_squared);
    int16x8_t v_four = vdupq_n_s16(4);
    int16x8_t v_three = vdupq_n_s16(3);
    uint16x8_t v_one = vdupq_n_u16(1);
    int16x8_t v_c32detect_min = vdupq_n_s16(pv->comb32detect_min);
    int16x8_t v_c32detect_max = vdupq_n_s16(pv->comb32detect_max);
    uint16x8_t v_exhaustive_check = vdupq_n_u16(pv->force_exaustive_check);

    for (int y = segment_start; y < segment_stop; y++)
    {
        // We need to examine a column of 5 pixels
        // in the prev, cur, and next frames.
        const pixel *prev = &((const pixel *)pv->ref[0]->plane[0].data)[y * stride_prev];
        const pixel *cur  = &((const pixel *)pv->ref[1]->plane[0].data)[y * stride_cur];
        const pixel *next = &((const pixel *)pv->ref[2]->plane[0].data)[y * stride_next];
        uint8_t *mask = &pv->mask->plane[0].data[y * mask_stride];

        memset(mask, 0, mask_stride);
        for (int x = 0; x < width; x+=8)
        {
            uint16x8_t mask_vec = vdupq_n_u16(0);

            int16x8_t cur_vec = vreinterpretq_s16_u16(vmovl_u8(vld1_u8((uint8_t*)cur)));
            int16x8_t cur_up1_vec = vreinterpretq_s16_u16(vmovl_u8(vld1_u8((uint8_t*)cur + up_1)));
            int16x8_t cur_down1_vec = vreinterpretq_s16_u16(vmovl_u8(vld1_u8((uint8_t*)cur + down_1)));

            int16x8_t up_diff_vec = vsubq_s16(cur_vec, cur_up1_vec);
            int16x8_t down_diff_vec = vsubq_s16(cur_vec, cur_down1_vec);

            uint16x8_t cond1 = vcgtq_s16(up_diff_vec, v_athresh);
            uint16x8_t cond2 = vcgtq_s16(down_diff_vec, v_athresh);
            uint16x8_t cond3 = vcltq_s16(up_diff_vec, v_athresh_neg);
            uint16x8_t cond4 = vcltq_s16(down_diff_vec, v_athresh_neg);

            uint16x8_t condition1 = vandq_u16(cond1, cond2);
            uint16x8_t condition2 = vandq_u16(cond3, cond4);
            uint16x8_t condition = vorrq_u16(condition1, condition2);

            if(vmaxvq_u16(condition) > 0)
            {
                uint16x8_t motion = vdupq_n_u16(0);
                uint16x8_t motion1 = vdupq_n_u16(0);
                if (mthresh > 0)
                {
                    int16x8_t prev_vec = vreinterpretq_s16_u16(vmovl_u8(vld1_u8((uint8_t*)prev)));
                    int16x8_t next_up1_vec = vreinterpretq_s16_u16(vmovl_u8(vld1_u8((uint8_t*)next + up_1_next)));
                    int16x8_t next_down1_vec = vreinterpretq_s16_u16(vmovl_u8(vld1_u8((uint8_t*)next + down_1_next)));
                    int16x8_t abs_diff1 = vabsq_s16(vsubq_s16(prev_vec, cur_vec));
                    int16x8_t abs_diff2 = vabsq_s16(vsubq_s16(cur_up1_vec, next_up1_vec));
                    int16x8_t abs_diff3 = vabsq_s16(vsubq_s16(cur_down1_vec, next_down1_vec));

                    uint16x8_t motion_cond1 = vcgtq_s16(abs_diff1, v_mthresh);
                    uint16x8_t motion_cond2 = vcgtq_s16(abs_diff2, v_mthresh);
                    uint16x8_t motion_cond3 = vcgtq_s16(abs_diff3, v_mthresh);

                    motion = vandq_u16(vandq_u16(motion_cond1, motion_cond2), motion_cond3);

                    int16x8_t next_vec = vreinterpretq_s16_u16(vmovl_u8(vld1_u8((uint8_t*)next)));
                    int16x8_t prev_up1_vec = vreinterpretq_s16_u16(vmovl_u8(vld1_u8((uint8_t*)prev + up_1_prev)));
                    int16x8_t prev_down1_vec = vreinterpretq_s16_u16(vmovl_u8(vld1_u8((uint8_t*)prev + down_1_prev)));
                    int16x8_t abs_diff4 = vabsq_s16(vsubq_s16(next_vec, cur_vec));
                    int16x8_t abs_diff5 = vabsq_s16(vsubq_s16(prev_up1_vec, cur_up1_vec));
                    int16x8_t abs_diff6 = vabsq_s16(vsubq_s16(prev_down1_vec, cur_down1_vec));

                    uint16x8_t motion_cond4 = vcgtq_s16(abs_diff4, v_mthresh);
                    uint16x8_t motion_cond5 = vcgtq_s16(abs_diff5, v_mthresh);
                    uint16x8_t motion_cond6 = vcgtq_s16(abs_diff6, v_mthresh);

                    motion1 = vandq_u16(vandq_u16(motion_cond4, motion_cond5), motion_cond6);
                    motion = vorrq_u16(motion, motion1);
                }
                else
                {
                    motion = vdupq_n_u16(1);
                }
                uint16x8_t motion_check = vorrq_u16(motion, v_exhaustive_check);
                motion_check = vcgtq_u16(motion_check, mask_vec);

                int16x8_t cur_up2_vec = vreinterpretq_s16_u16(vmovl_u8(vld1_u8((uint8_t*)cur + up_2)));
                int16x8_t cur_down2_vec = vreinterpretq_s16_u16(vmovl_u8(vld1_u8((uint8_t*)cur + down_2)));
                switch(spatial_metric)
                {
                    case 0:
                    {
                        uint16x8_t cond_c32_detect_min = vcltq_s16(vabsq_s16(vsubq_s16(cur_vec, cur_down2_vec)), v_c32detect_min);
                        uint16x8_t cond_c32_detect_max = vcgtq_s16(vabsq_s16(vsubq_s16(cur_vec, cur_down1_vec)), v_c32detect_max);

                        uint16x8_t s_metric_0_vec = vandq_u16(cond_c32_detect_min, cond_c32_detect_max);
                        mask_vec = vandq_u16(s_metric_0_vec, motion_check);
                        mask_vec = vandq_u16(mask_vec, condition);
                        mask_vec = vandq_u16(mask_vec, v_one);

                        vst1_u8(&mask[x], vmovn_u16(mask_vec));
                        break;
                    }
                    case 1:
                    {
                        int16x8_t s_metric_1_diff1 = vsubq_s16(cur_up1_vec, cur_vec);
                        int16x8_t s_metric_1_diff2 = vsubq_s16(cur_down1_vec, cur_vec);
                        int16x8_t s_metric_1_mul = vmulq_s16(s_metric_1_diff1, s_metric_1_diff2);
                        uint16x8_t s_metric_1_vec = vcgtq_s16(s_metric_1_mul, v_athresh_squared);
                        mask_vec = vandq_u16(s_metric_1_vec, motion_check);
                        mask_vec = vandq_u16(mask_vec, condition);
                        mask_vec = vandq_u16(mask_vec, v_one);

                        vst1_u8(&mask[x], vmovn_u16(mask_vec));
                        break;
                    }
                    case 2:
                    {
                        int16x8_t combing1 = vabsq_s16(vsubq_s16(vaddq_s16(vaddq_s16(cur_up2_vec, vmulq_s16(cur_vec, v_four)),cur_down2_vec), vmulq_s16(vaddq_s16(cur_up1_vec, cur_down1_vec), v_three)));
                        uint16x8_t s_metric_2_vec = vcgtq_s16(combing1, v_athresh6);

                        mask_vec = vandq_u16(s_metric_2_vec, motion_check);
                        mask_vec = vandq_u16(mask_vec, condition);
                        mask_vec = vandq_u16(mask_vec, v_one);
                        vst1_u8(&mask[x], vmovn_u16(mask_vec));
                        break;
                    }
                }

            }
            cur+=8;
            prev+=8;
            next+=8;
        }
    }
}
#endif
#else

static void FUNC(detect_combed_segment)(hb_filter_private_t *pv,
                                        int segment_start, int segment_stop)
{
    // A mishmash of various comb detection tricks
    // picked up from neuron2's Decomb plugin for
    // AviSynth and tritical's IsCombedT and
    // IsCombedTIVTC plugins.

    // Comb scoring algorithm
    const int spatial_metric  = pv->spatial_metric;
    const int mthresh         = pv->motion_threshold;
    const int athresh         = pv->spatial_threshold;
    const int athresh_squared = pv->spatial_threshold_squared;
    const int athresh6        = pv->spatial_threshold6;

    // One pass for Y
    const int stride_prev  = pv->ref[0]->plane[0].stride / pv->bps;
    const int stride_cur   = pv->ref[1]->plane[0].stride / pv->bps;
    const int stride_next  = pv->ref[2]->plane[0].stride / pv->bps;
    const int width   = pv->ref[0]->plane[0].width;
    const int height  = pv->ref[0]->plane[0].height;
    const int mask_stride = pv->mask->plane[0].stride;

    // Comb detection has to start at y = 2 and end at
    // y = height - 2, because it needs to examine
    // 2 pixels above and 2 below the current pixel.
    if (segment_start < 2)
    {
        segment_start = 2;
    }
    if (segment_stop > height - 2)
    {
        segment_stop = height - 2;
    }

    // These are just to make the buffer locations easier to read.
    const int up_1_prev    = -1 * stride_prev;
    const int down_1_prev  =      stride_prev;

    const int up_2    = -2 * stride_cur;
    const int up_1    = -1 * stride_cur;
    const int down_1  =      stride_cur;
    const int down_2  =  2 * stride_cur;

    const int up_1_next    = -1 * stride_next;
    const int down_1_next =       stride_next;

    for (int y = segment_start; y < segment_stop; y++)
    {
        // We need to examine a column of 5 pixels
        // in the prev, cur, and next frames.
        const pixel *prev = &((const pixel *)pv->ref[0]->plane[0].data)[y * stride_prev];
        const pixel *cur  = &((const pixel *)pv->ref[1]->plane[0].data)[y * stride_cur];
        const pixel *next = &((const pixel *)pv->ref[2]->plane[0].data)[y * stride_next];
        uint8_t *mask = &pv->mask->plane[0].data[y * mask_stride];

        memset(mask, 0, mask_stride);

        for (int x = 0; x < width; x++)
        {
            const int up_diff = cur[0] - cur[up_1];
            const int down_diff = cur[0] - cur[down_1];

            if ((up_diff >  athresh && down_diff >  athresh) ||
                (up_diff < -athresh && down_diff < -athresh))
            {
                // The pixel above and below are different,
                // and they change in the same "direction" too.
                int motion = 0;
                if (mthresh > 0)
                {
                    // Make sure there's sufficient motion between frame t-1 to frame t+1.
                    if (abs(prev[0]     - cur[0]           ) > mthresh &&
                        abs(cur[up_1]   - next[up_1_next]  ) > mthresh &&
                        abs(cur[down_1] - next[down_1_next]) > mthresh)
                    {
                        motion++;
                    }
                    if (abs(next[0]           - cur[0]     ) > mthresh &&
                        abs(prev[up_1_prev]   - cur[up_1]  ) > mthresh &&
                        abs(prev[down_1_prev] - cur[down_1]) > mthresh)
                    {
                        motion++;
                    }
                }
                else
                {
                    // User doesn't want to check for motion,
                    // so move on to the spatial check.
                    motion = 1;
                }

                // If motion, or we can't measure motion yet...
                if (motion || pv->force_exaustive_check)
                {
                    // That means it's time for the spatial check.
                    // We've got several options here.
                    if (spatial_metric == 0)
                    {
                        // Simple 32detect style comb detection.
                        if ((abs(cur[0] - cur[down_2]) < pv->comb32detect_min) &&
                            (abs(cur[0] - cur[down_1]) > pv->comb32detect_max))
                        {
                            mask[0] = 1;
                        }
                    }
                    else if (spatial_metric == 1)
                    {
                        // This, for comparison, is what IsCombed uses.
                        // It's better, but still noise sensitive.
                        const int combing = (cur[up_1] - cur[0]) *
                                            (cur[down_1] - cur[0]);

                        if (combing > athresh_squared)
                        {
                            mask[0] = 1;
                        }
                    }
                    else if (spatial_metric == 2)
                    {
                        // Tritical's noise-resistant combing scorer.
                        // The check is done on a bob+blur convolution.
                        const int combing = abs( cur[up_2]
                                            + ( 4 * cur[0] )
                                            + cur[down_2]
                                            - ( 3 * ( cur[up_1]
                                                     + cur[down_1] ) ) );

                        // If the frame is sufficiently combed,
                        // then mark it down on the mask as 1.
                        if (combing > athresh6)
                        {
                            mask[0] = 1;
                        }
                    }
                }
            }

            cur++;
            prev++;
            next++;
            mask++;
        }
    }
}
#endif

#undef pixel
#undef FUNC

/* nlmeans_template.c

   Copyright (c) 2013 Dirk Farin
   Copyright (c) 2003-2026 HandBrake Team
   This file is part of the HandBrake source code
   Homepage: <http://handbrake.fr/>.
   It may be used under the terms of the GNU General Public License v2.
   For full terms see the file COPYING file or visit http://www.gnu.org/licenses/gpl-2.0.html
 */

#ifdef pixel
#   undef pixel
#endif
#ifdef pixel_2
#   undef pixel_2
#endif
#ifdef integral_pixel
#   undef integral_pixel
#endif
#ifdef pixel_diff
#   undef pixel_diff
#endif
#ifdef pixel_diff_2
#   undef pixel_diff_2
#endif

#if BIT_DEPTH > 8
#   define pixel   uint16_t
#   define pixel_2 uint32_t
#   define integral_pixel uint64_t
#   define pixel_diff int32_t
#   define pixel_diff_2 int64_t
#   define FUNC(name) name##_##16
#else
#   define pixel   uint8_t
#   define pixel_2 uint16_t
#   define integral_pixel uint32_t
#   define pixel_diff int16_t
#   define pixel_diff_2 int32_t
#   define FUNC(name) name##_##8
#endif

static void FUNC(nlmeans_border)(pixel *src,
                                 const int w,
                                 const int h,
                                 const int border)
{
    const int bw = w + 2 * border;
    pixel *image = src + border + bw * border;

    // Create faux borders using edge pixels
    for (int y = 0; y < h; y++)
    {
        for (int x = 0; x < border; x++)
        {
            *(image + y*bw - x - 1) = *(image + y*bw + x);
            *(image + y*bw + x + w) = *(image + y*bw - x + (w-1));
        }
    }
    for (int y = 0; y < border; y++)
    {
        memcpy(image - border - (y+1)*bw, image - border +       y*bw, bw * sizeof(pixel));
        memcpy(image - border + (y+h)*bw, image - border + (h-y-1)*bw, bw * sizeof(pixel));
    }

}

static void FUNC(nlmeans_deborder)(const BorderedPlane *src,
                                   void *in_dst,
                                   const int w,
                                   const int s,
                                   const int h)
{
    pixel *dst = in_dst;
    const int bw = src->w + 2 * src->border;
    pixel *image = ((pixel *)src->mem) + src->border + bw * src->border;

    int width = w;
    if (src->w < width)
    {
        width = src->w;
    }

    // Copy main image
    for (int y = 0; y < h; y++)
    {
        memcpy(dst + y * s, image + y * bw, width * sizeof(pixel));
    }

}

static void FUNC(nlmeans_alloc)(const void *in_src,
                                const int src_w,
                                const int src_s,
                                const int src_h,
                                BorderedPlane *dst,
                                const int border)
{
    const int bw = src_w + 2 * border;
    const int bh = src_h + 2 * border;

    const pixel *src = in_src;

    // Reuse slot in buffer pool unless frame geometry changed
    pixel *mem = dst->mem;
    if (mem == NULL ||
        dst->w != src_w || dst->h != src_h || dst->border != border)
    {
        free(mem);
        if (dst->mem_pre != NULL && dst->mem_pre != dst->mem)
        {
            free(dst->mem_pre);
        }
        dst->mem_pre   = NULL;
        dst->image_pre = NULL;
        mem = malloc(bw * bh * sizeof(pixel));
    }
    pixel *image = mem + border + bw * border;

    // Copy main image
    for (int y = 0; y < src_h; y++)
    {
        memcpy(image + y * bw, src + y * src_s, src_w * sizeof(pixel));
    }

    dst->mem       = mem;
    dst->image     = image;
    dst->w         = src_w;
    dst->h         = src_h;
    dst->border    = border;

    FUNC(nlmeans_border)(dst->mem, dst->w, dst->h, dst->border);
    if (dst->mem_pre == NULL)
    {
        // Actual prefilter will allocate a separate buffer and replace this alias
        dst->mem_pre   = dst->mem;
        dst->image_pre = dst->image;
    }
    dst->prefiltered = 0;

}

static void FUNC(nlmeans_filter_mean)(const pixel *src,
                                            pixel *dst,
                                      const int w,
                                      const int h,
                                      const int border,
                                      const int size)
{

    // Mean filter
    const int bw = w + 2 * border;
    const int offset_min = -((size - 1) /2);
    const int offset_max =   (size + 1) /2;
    const double pixel_weight = 1.0 / (size * size);
    pixel_2 pixel_sum;
    for (int y = 0; y < h; y++)
    {
        for (int x = 0; x < w; x++)
        {
            pixel_sum = 0;
            for (int k = offset_min; k < offset_max; k++)
            {
                for (int j = offset_min; j < offset_max; j++)
                {
                    pixel_sum = pixel_sum + *(src + bw*(y+j) + (x+k));
                }
            }
            *(dst + bw*y + x) = (pixel)(pixel_sum * pixel_weight);
        }
    }

}

static pixel FUNC(nlmeans_filter_median_opt)(pixel  *pixels,
                                             const int size)
{

    // Optimized sorting networks
    if (size == 3)
    {
        /* opt_med9() via Nicolas Devillard
         * http://ndevilla.free.fr/median/median.pdf
         */
        NLMEANS_SORT(pixels[1], pixels[2]); NLMEANS_SORT(pixels[4], pixels[5]); NLMEANS_SORT(pixels[7], pixels[8]);
        NLMEANS_SORT(pixels[0], pixels[1]); NLMEANS_SORT(pixels[3], pixels[4]); NLMEANS_SORT(pixels[6], pixels[7]);
        NLMEANS_SORT(pixels[1], pixels[2]); NLMEANS_SORT(pixels[4], pixels[5]); NLMEANS_SORT(pixels[7], pixels[8]);
        NLMEANS_SORT(pixels[0], pixels[3]); NLMEANS_SORT(pixels[5], pixels[8]); NLMEANS_SORT(pixels[4], pixels[7]);
        NLMEANS_SORT(pixels[3], pixels[6]); NLMEANS_SORT(pixels[1], pixels[4]); NLMEANS_SORT(pixels[2], pixels[5]);
        NLMEANS_SORT(pixels[4], pixels[7]); NLMEANS_SORT(pixels[4], pixels[2]); NLMEANS_SORT(pixels[6], pixels[4]);
        NLMEANS_SORT(pixels[4], pixels[2]);
        return pixels[4];
    }
    else if (size == 5)
    {
        /* opt_med25() via Nicolas Devillard
         * http://ndevilla.free.fr/median/median.pdf
         */
        NLMEANS_SORT(pixels[0],  pixels[1]);  NLMEANS_SORT(pixels[3],  pixels[4]);  NLMEANS_SORT(pixels[2],  pixels[4]);
        NLMEANS_SORT(pixels[2],  pixels[3]);  NLMEANS_SORT(pixels[6],  pixels[7]);  NLMEANS_SORT(pixels[5],  pixels[7]);
        NLMEANS_SORT(pixels[5],  pixels[6]);  NLMEANS_SORT(pixels[9],  pixels[10]); NLMEANS_SORT(pixels[8],  pixels[10]);
        NLMEANS_SORT(pixels[8],  pixels[9]);  NLMEANS_SORT(pixels[12], pixels[13]); NLMEANS_SORT(pixels[11], pixels[13]);
        NLMEANS_SORT(pixels[11], pixels[12]); NLMEANS_SORT(pixels[15], pixels[16]); NLMEANS_SORT(pixels[14], pixels[16]);
        NLMEANS_SORT(pixels[14], pixels[15]); NLMEANS_SORT(pixels[18], pixels[19]); NLMEANS_SORT(pixels[17], pixels[19]);
        NLMEANS_SORT(pixels[17], pixels[18]); NLMEANS_SORT(pixels[21], pixels[22]); NLMEANS_SORT(pixels[20], pixels[22]);
        NLMEANS_SORT(pixels[20], pixels[21]); NLMEANS_SORT(pixels[23], pixels[24]); NLMEANS_SORT(pixels[2],  pixels[5]);
        NLMEANS_SORT(pixels[3],  pixels[6]);  NLMEANS_SORT(pixels[0],  pixels[6]);  NLMEANS_SORT(pixels[0],  pixels[3]);
        NLMEANS_SORT(pixels[4],  pixels[7]);  NLMEANS_SORT(pixels[1],  pixels[7]);  NLMEANS_SORT(pixels[1],  pixels[4]);
        NLMEANS_SORT(pixels[11], pixels[14]); NLMEANS_SORT(pixels[8],  pixels[14]); NLMEANS_SORT(pixels[8],  pixels[11]);
        NLMEANS_SORT(pixels[12], pixels[15]); NLMEANS_SORT(pixels[9],  pixels[15]); NLMEANS_SORT(pixels[9],  pixels[12]);
        NLMEANS_SORT(pixels[13], pixels[16]); NLMEANS_SORT(pixels[10], pixels[16]); NLMEANS_SORT(pixels[10], pixels[13]);
        NLMEANS_SORT(pixels[20], pixels[23]); NLMEANS_SORT(pixels[17], pixels[23]); NLMEANS_SORT(pixels[17], pixels[20]);
        NLMEANS_SORT(pixels[21], pixels[24]); NLMEANS_SORT(pixels[18], pixels[24]); NLMEANS_SORT(pixels[18], pixels[21]);
        NLMEANS_SORT(pixels[19], pixels[22]); NLMEANS_SORT(pixels[8],  pixels[17]); NLMEANS_SORT(pixels[9],  pixels[18]);
        NLMEANS_SORT(pixels[0],  pixels[18]); NLMEANS_SORT(pixels[0],  pixels[9]);  NLMEANS_SORT(pixels[10], pixels[19]);
        NLMEANS_SORT(pixels[1],  pixels[19]); NLMEANS_SORT(pixels[1],  pixels[10]); NLMEANS_SORT(pixels[11], pixels[20]);
        NLMEANS_SORT(pixels[2],  pixels[20]); NLMEANS_SORT(pixels[2],  pixels[11]); NLMEANS_SORT(pixels[12], pixels[21]);
        NLMEANS_SORT(pixels[3],  pixels[21]); NLMEANS_SORT(pixels[3],  pixels[12]); NLMEANS_SORT(pixels[13], pixels[22]);
        NLMEANS_SORT(pixels[4],  pixels[22]); NLMEANS_SORT(pixels[4],  pixels[13]); NLMEANS_SORT(pixels[14], pixels[23]);
        NLMEANS_SORT(pixels[5],  pixels[23]); NLMEANS_SORT(pixels[5],  pixels[14]); NLMEANS_SORT(pixels[15], pixels[24]);
        NLMEANS_SORT(pixels[6],  pixels[24]); NLMEANS_SORT(pixels[6],  pixels[15]); NLMEANS_SORT(pixels[7],  pixels[16]);
        NLMEANS_SORT(pixels[7],  pixels[19]); NLMEANS_SORT(pixels[13], pixels[21]); NLMEANS_SORT(pixels[15], pixels[23]);
        NLMEANS_SORT(pixels[7],  pixels[13]); NLMEANS_SORT(pixels[7],  pixels[15]); NLMEANS_SORT(pixels[1],  pixels[9]);
        NLMEANS_SORT(pixels[3],  pixels[11]); NLMEANS_SORT(pixels[5],  pixels[17]); NLMEANS_SORT(pixels[11], pixels[17]);
        NLMEANS_SORT(pixels[9],  pixels[17]); NLMEANS_SORT(pixels[4],  pixels[10]); NLMEANS_SORT(pixels[6],  pixels[12]);
        NLMEANS_SORT(pixels[7],  pixels[14]); NLMEANS_SORT(pixels[4],  pixels[6]);  NLMEANS_SORT(pixels[4],  pixels[7]);
        NLMEANS_SORT(pixels[12], pixels[14]); NLMEANS_SORT(pixels[10], pixels[14]); NLMEANS_SORT(pixels[6],  pixels[7]);
        NLMEANS_SORT(pixels[10], pixels[12]); NLMEANS_SORT(pixels[6],  pixels[10]); NLMEANS_SORT(pixels[6],  pixels[17]);
        NLMEANS_SORT(pixels[12], pixels[17]); NLMEANS_SORT(pixels[7],  pixels[17]); NLMEANS_SORT(pixels[7],  pixels[10]);
        NLMEANS_SORT(pixels[12], pixels[18]); NLMEANS_SORT(pixels[7],  pixels[12]); NLMEANS_SORT(pixels[10], pixels[18]);
        NLMEANS_SORT(pixels[12], pixels[20]); NLMEANS_SORT(pixels[10], pixels[20]); NLMEANS_SORT(pixels[10], pixels[12]);
        return pixels[12];
    }

    // Network for size not implemented
    return pixels[(int)((size * size)/2)];

}

static void FUNC(nlmeans_filter_median)(const pixel *src,
                                              pixel *dst,
                                        const int w,
                                        const int h,
                                        const int border,
                                        const int size)
{
    // Median filter
    const int bw = w + 2 * border;
    const int offset_min = -((size - 1) /2);
    const int offset_max =   (size + 1) /2;
    int index;
    pixel pixels[size * size];
    for (int y = 0; y < h; y++)
    {
        for (int x = 0; x < w; x++)
        {
            index = 0;
            for (int k = offset_min; k < offset_max; k++)
            {
                for (int j = offset_min; j < offset_max; j++)
                {
                    pixels[index] = *(src + bw*(y+j) + (x+k));
                    index++;
                }
            }
            *(dst + bw*y + x) = FUNC(nlmeans_filter_median_opt)(pixels, size);
        }
    }

}

static void FUNC(nlmeans_filter_csm)(const pixel *src,
                                           pixel *dst,
                                     const int w,
                                     const int h,
                                     const int border,
                                     const int size)
{
    // CSM filter
    const int bw = w + 2 * border;
    const int offset_min = -((size - 1) /2);
    const int offset_max =   (size + 1) /2;
    pixel min,  max,
          min2, max2,
          min3, max3,
          median,
          pixel;
    for (int y = 0; y < h; y++)
    {
        for (int x = 0; x < w; x++)
        {
            for (int k = offset_min; k < offset_max; k++)
            {
                for (int j = offset_min; j < offset_max; j++)
                {
                    if (k == 0 && j == 0)
                    {
                        // Ignore origin
                        goto end;
                    }
                    pixel = *(src + bw*(y+j) + (x+k));
                    if (k == offset_min && j == offset_min)
                    {
                        // Start calculating neighborhood thresholds
                        min = pixel;
                        max = min;
                        goto end;
                    }
                    if (pixel < min)
                    {
                        min = pixel;
                    }
                    if (pixel > max)
                    {
                        max = pixel;
                    }
                }
                end:
                    continue;
            }

            // Final neighborhood thresholds
            // min = minimum neighbor pixel value
            // max = maximum neighbor pixel value

            // Median
            median = (min + max) / 2;

            // Additional thresholds for median-like filtering
            min2 = (min + median) / 2;
            max2 = (max + median) / 2;
            min3 = (min2 + median) / 2;
            max3 = (max2 + median) / 2;

            // Clamp to thresholds
            pixel = *(src + bw*(y) + (x));
            if (pixel < min)
            {
                *(dst + bw*y + x) = min;
            }
            else if (pixel > max)
            {
                *(dst + bw*y + x) = max;
            }
            else if (pixel < min2)
            {
                *(dst + bw*y + x) = min2;
            }
            else if (pixel > max2)
            {
                *(dst + bw*y + x) = max2;
            }
            else if (pixel < min3)
            {
                *(dst + bw*y + x) = min3;
            }
            else if (pixel > max3)
            {
                *(dst + bw*y + x) = max3;
            }
            else
            {
                *(dst + bw*y + x) = pixel;
            }
        }
    }
}

static void FUNC(nlmeans_filter_edgeboost)(const pixel *src,
                                                 pixel *dst,
                                           const int w,
                                           const int h,
                                           const int border)
{
    const int bw = w + 2 * border;
    const int bh = h + 2 * border;

    // Custom kernel
    const int kernel_size = 3;
    const int kernel[3][3] = {{-31, 0, 31},
                              {-44, 0, 44},
                              {-31, 0, 31}};
    const double kernel_coef = 1.0 / 126.42;

    // Detect edges
    const int offset_min = -((kernel_size - 1) /2);
    const int offset_max =   (kernel_size + 1) /2;
    pixel_2 pixel1;
    pixel_2 pixel2;
    pixel *mask_mem = calloc(bw * bh, sizeof(pixel));
    pixel *mask = mask_mem + border + bw * border;
    for (int y = 0; y < h; y++)
    {
        for (int x = 0; x < w; x++)
        {
            pixel1 = 0;
            pixel2 = 0;
            for (int k = offset_min; k < offset_max; k++)
            {
                for (int j = offset_min; j < offset_max; j++)
                {
                    pixel1 += kernel[j+1][k+1] * *(src + bw*(y+j) + (x+k));
                    pixel2 += kernel[k+1][j+1] * *(src + bw*(y+j) + (x+k));
                }
            }
            pixel1 = pixel1 > 0 ? pixel1 : -pixel1;
            pixel2 = pixel2 > 0 ? pixel2 : -pixel2;
            pixel1 = (pixel_2)(((double)pixel1 * kernel_coef) + 128);
            pixel2 = (pixel_2)(((double)pixel2 * kernel_coef) + 128);
            *(mask + bw*y + x) = (pixel)(pixel1 + pixel2);
            if (*(mask + bw*y + x) > 160)
            {
                *(mask + bw*y + x) = 235;
            }
            else if (*(mask + bw*y + x) > 16)
            {
                *(mask + bw*y + x) = 128;
            }
            else
            {
                *(mask + bw*y + x) = 16;
            }
        }
    }

    // Post-process and output
    int pixels;
    for (int y = 0; y < h; y++)
    {
        for (int x = 0; x < w; x++)
        {
            if (*(mask + bw*y + x) > 16)
            {
                // Count nearby edge pixels
                pixels = 0;
                for (int k = offset_min; k < offset_max; k++)
                {
                    for (int j = offset_min; j < offset_max; j++)
                    {
                        if (*(mask + bw*(y+j) + (x+k)) > 16)
                        {
                            pixels++;
                        }
                    }
                }
                // Remove false positive
                if (pixels < 3)
                {
                    *(mask + bw*y + x) = 16;
                }
                // Filter output
                if (*(mask + bw*y + x) > 16)
                {
                    if (*(mask + bw*y + x) == 235)
                    {
                        *(dst + bw*y + x) = (3 * *(src + bw*y + x) + 1 * *(dst + bw*y + x)) /4;
                    }
                    else
                    {
                        *(dst + bw*y + x) = (2 * *(src + bw*y + x) + 3 * *(dst + bw*y + x)) /5;
                    }
                    //*(dst + bw*y + x) = *(mask + bw*y + x); // Overlay mask
                }
            }
            //*(dst + bw*y + x) = *(mask + bw*y + x); // Full mask
        }
    }

    free(mask_mem);
}

static void FUNC(nlmeans_prefilter)(BorderedPlane *src,
                                    const int filter_type)
{
    hb_lock(src->mutex);
    if (src->prefiltered == 1)
    {
        hb_unlock(src->mutex);
        return;
    }

    if (filter_type & NLMEANS_PREFILTER_MODE_MEAN3X3   ||
        filter_type & NLMEANS_PREFILTER_MODE_MEAN5X5   ||
        filter_type & NLMEANS_PREFILTER_MODE_MEDIAN3X3 ||
        filter_type & NLMEANS_PREFILTER_MODE_MEDIAN5X5 ||
        filter_type & NLMEANS_PREFILTER_MODE_CSM3X3    ||
        filter_type & NLMEANS_PREFILTER_MODE_CSM5X5)
    {

        // Source image
        const pixel *mem   = src->mem;
        const pixel *image = src->image;
        const int border     = src->border;
        const int w          = src->w;
        const int h          = src->h;
        const int bw         = w + 2 * border;
        const int bh         = h + 2 * border;

        // Duplicate plane, reusing buffer pool if available
        pixel *mem_pre = src->mem_pre;
        if (mem_pre == mem)
        {
            // Replace source memory alias with a real allocation for the prefilter buffer
            mem_pre = malloc(bw * bh * sizeof(pixel));
        }
        pixel *image_pre = mem_pre + border + bw * border;

        // Filter plane; should already have at least 2px extra border on each side
        if (filter_type & NLMEANS_PREFILTER_MODE_CSM5X5)
        {
            // CSM 5x5
            FUNC(nlmeans_filter_csm)(image, image_pre, w, h, border, 5);
        }
        else if (filter_type & NLMEANS_PREFILTER_MODE_CSM3X3)
        {
            // CSM 3x3
            FUNC(nlmeans_filter_csm)(image, image_pre, w, h, border, 3);
        }
        else if (filter_type & NLMEANS_PREFILTER_MODE_MEDIAN5X5)
        {
            // Median 5x5
            FUNC(nlmeans_filter_median)(image, image_pre, w, h, border, 5);
        }
        else if (filter_type & NLMEANS_PREFILTER_MODE_MEDIAN3X3)
        {
            // Median 3x3
            FUNC(nlmeans_filter_median)(image, image_pre, w, h, border, 3);
        }
        else if (filter_type & NLMEANS_PREFILTER_MODE_MEAN5X5)
        {
            // Mean 5x5
            FUNC(nlmeans_filter_mean)(image, image_pre, w, h, border, 5);
        }
        else if (filter_type & NLMEANS_PREFILTER_MODE_MEAN3X3)
        {
            // Mean 3x3
            FUNC(nlmeans_filter_mean)(image, image_pre, w, h, border, 3);
        }

        // Restore edges
        if (filter_type & NLMEANS_PREFILTER_MODE_EDGEBOOST)
        {
            FUNC(nlmeans_filter_edgeboost)(image, image_pre, w, h, border);
        }

        // Blend source and destination main image pixels for lesser effect
        // Border pixels are skipped here and recreated afterward
        int wet = 1;
        int dry = 0;
        if (filter_type & NLMEANS_PREFILTER_MODE_REDUCE50 &&
            filter_type & NLMEANS_PREFILTER_MODE_REDUCE25)
        {
            wet = 1;
            dry = 3;
        }
        else if (filter_type & NLMEANS_PREFILTER_MODE_REDUCE50)
        {
            wet = 1;
            dry = 1;
        }
        else if (filter_type & NLMEANS_PREFILTER_MODE_REDUCE25)
        {
            wet = 3;
            dry = 1;
        }
        if (dry > 0)
        {
            const pixel *s;
            pixel *d;
            for (int y = 0; y < h; y++)
            {
                s = image     + y * bw;
                d = image_pre + y * bw;
                for (int x = 0; x < w; x++)
                {
                    d[x] = (pixel)((wet * d[x] + dry * s[x]) / (wet + dry));
                }
            }
        }

        // Recreate borders
        FUNC(nlmeans_border)(mem_pre, w, h, border);

        // Assign result
        if (filter_type & NLMEANS_PREFILTER_MODE_PASSTHRU)
        {
            // When passing through a prefiltered image, swap buffers
            // so that the slot correctly retains ownership of both
            void *mem_out   = src->mem;
            void *image_out = src->image;
            src->mem        = mem_pre;
            src->image      = image_pre;
            src->mem_pre    = mem_out;
            src->image_pre  = image_out;
        }
        else
        {
            src->mem_pre   = mem_pre;
            src->image_pre = image_pre;
        }

    }
    src->prefiltered = 1;
    hb_unlock(src->mutex);
}

static void FUNC(build_integral_scalar)(void *integral,
                                        int       integral_stride,
                                  const void  *in_src,
                                  const void  *in_src_pre,
                                  const void  *in_compare,
                                  const void  *in_compare_pre,
                                        int    w,
                                        int    border,
                                        int    dst_w,
                                        int    dst_h,
                                        int    dx,
                                        int    dy,
                                        int    n)
{
    const int bw = w + 2 * border;
    const int n_half = (n-1) /2;

    const pixel *src_pre      = (const pixel *)in_src_pre;
    const pixel *compare_pre  = (const pixel *)in_compare_pre;

    for (int y = 0; y < dst_h + n; y++)
    {
        const pixel *p1 = src_pre     + (y-n_half   )*bw - n_half;
        const pixel *p2 = compare_pre + (y-n_half+dy)*bw - n_half + dx;
        const integral_pixel *prev = (const integral_pixel *)(integral) + ((y > 0 ? y-1 : 0) * integral_stride);
        integral_pixel *out = (integral_pixel *)(integral) + (y*integral_stride);

        integral_pixel pixel_sum = 0;
        for (int x = 0; x < dst_w + n; x++)
        {
            // Square the difference between the two pixels and add to the integral sum
            pixel_diff diff = (pixel_diff)(*p1) - (pixel_diff)(*p2);
            pixel_sum += (integral_pixel)((pixel_diff_2)(diff) * diff);
            *out = pixel_sum + (y > 0 ? *prev : 0);

            prev++;
            out++;
            p1++;
            p2++;
        }
    }
}

#if defined(NLMEANS_NEON_AVERAGE) && BIT_DEPTH == 8
// Adds the squared differences of row a/b to the column sums and, when oa is
// given, subtracts those of row oa/ob. Results are exact patch column sums
// (at most NLMEANS_PATCH_SIZE_MAX * 255^2), so the uint32 arithmetic never wraps
// at the end of an update.
static void FUNC(nlmeans_colsum_row)(uint32_t *colsum,
                                     int cols,
                               const pixel *a,
                               const pixel *b,
                               const pixel *oa,
                               const pixel *ob)
{
    int x = 0;
    for (; x + 16 <= cols; x += 16)
    {
        const uint8x16_t d  = vabdq_u8(vld1q_u8(a + x), vld1q_u8(b + x));
        const uint16x8_t lo = vmull_u8(vget_low_u8(d),  vget_low_u8(d));
        const uint16x8_t hi = vmull_u8(vget_high_u8(d), vget_high_u8(d));
        uint32x4_t c0 = vaddw_u16(vld1q_u32(colsum + x),      vget_low_u16(lo));
        uint32x4_t c1 = vaddw_u16(vld1q_u32(colsum + x + 4),  vget_high_u16(lo));
        uint32x4_t c2 = vaddw_u16(vld1q_u32(colsum + x + 8),  vget_low_u16(hi));
        uint32x4_t c3 = vaddw_u16(vld1q_u32(colsum + x + 12), vget_high_u16(hi));
        if (oa)
        {
            const uint8x16_t e   = vabdq_u8(vld1q_u8(oa + x), vld1q_u8(ob + x));
            const uint16x8_t olo = vmull_u8(vget_low_u8(e),  vget_low_u8(e));
            const uint16x8_t ohi = vmull_u8(vget_high_u8(e), vget_high_u8(e));
            c0 = vsubw_u16(c0, vget_low_u16(olo));
            c1 = vsubw_u16(c1, vget_high_u16(olo));
            c2 = vsubw_u16(c2, vget_low_u16(ohi));
            c3 = vsubw_u16(c3, vget_high_u16(ohi));
        }
        vst1q_u32(colsum + x,      c0);
        vst1q_u32(colsum + x + 4,  c1);
        vst1q_u32(colsum + x + 8,  c2);
        vst1q_u32(colsum + x + 12, c3);
    }
    for (; x < cols; x++)
    {
        const int d = (int)a[x] - (int)b[x];
        uint32_t v = colsum[x] + (uint32_t)(d * d);
        if (oa)
        {
            const int e = (int)oa[x] - (int)ob[x];
            v -= (uint32_t)(e * e);
        }
        colsum[x] = v;
    }
}

#if NLMEANS_EXPSIZE == 128
// exptable indices of 16 pixels as bytes. Rejected lanes (diff >= diff_max)
// get index NLMEANS_EXPSIZE - 1, whose entry nlmeans_init always sets to 0,
// so their weight is +0.0f exactly as with the explicit mask. When masked is
// 0 the caller has established that every rejected diff already maps to an
// index >= NLMEANS_EXPSIZE - 1 (see nlmeans_row_neon), so the clamp alone
// gives the same index.
static inline __attribute__((always_inline))
uint8x16_t FUNC(nlmeans_idx16_neon)(const uint32_t *cs,
                                    int n,
                                    int masked,
                                    uint32x4_t dm,
                                    uint32x4_t dm_mask,
                                    uint32x4_t idx_max,
                                    float32x4_t wft)
{
    uint32x4_t idx[4];
    for (int k = 0; k < 4; k++)
    {
        uint32x4_t d = vld1q_u32(cs + 4*k);
        for (int j = 1; j < n; j++)
        {
            d = vaddq_u32(d, vld1q_u32(cs + 4*k + j));
        }
        const int32x4_t  fidx  = vcvtq_s32_f32(vmulq_f32(vcvtq_f32_u32(d), wft));
        idx[k] = vminq_u32(vreinterpretq_u32_s32(fidx), idx_max);
        if (masked)
        {
            const uint32x4_t valid = vorrq_u32(vcltq_u32(d, dm), dm_mask);
            idx[k] = vorrq_u32(idx[k], vbicq_u32(idx_max, valid));
        }
    }
    return vcombine_u8(vmovn_u16(vcombine_u16(vmovn_u32(idx[0]), vmovn_u32(idx[1]))),
                       vmovn_u16(vcombine_u16(vmovn_u32(idx[2]), vmovn_u32(idx[3]))));
}

// Reassembles 16 exact exptable float bit patterns from their 4 byte planes.
static inline __attribute__((always_inline))
void FUNC(nlmeans_zip_bytes_neon)(const uint8x16_t b[4], uint32x4_t wbits[4])
{
    const uint8x16x2_t z01 = vzipq_u8(b[0], b[1]);
    const uint8x16x2_t z23 = vzipq_u8(b[2], b[3]);
    const uint16x8x2_t wlo = vzipq_u16(vreinterpretq_u16_u8(z01.val[0]), vreinterpretq_u16_u8(z23.val[0]));
    const uint16x8x2_t whi = vzipq_u16(vreinterpretq_u16_u8(z01.val[1]), vreinterpretq_u16_u8(z23.val[1]));
    wbits[0] = vreinterpretq_u32_u16(wlo.val[0]);
    wbits[1] = vreinterpretq_u32_u16(wlo.val[1]);
    wbits[2] = vreinterpretq_u32_u16(whi.val[0]);
    wbits[3] = vreinterpretq_u32_u16(whi.val[1]);
}

// Same per-pixel accumulation expressions as the scalar loop.
static inline __attribute__((always_inline))
void FUNC(nlmeans_acc16_neon)(float *ws, float *ps, const pixel *cmp, const uint32x4_t wbits[4])
{
    const uint8x16_t c16  = vld1q_u8(cmp);
    const uint16x8_t c_lo = vmovl_u8(vget_low_u8(c16));
    const uint16x8_t c_hi = vmovl_high_u8(c16);
    const float32x4_t c[4] = { vcvtq_f32_u32(vmovl_u16(vget_low_u16(c_lo))), vcvtq_f32_u32(vmovl_high_u16(c_lo)),
                               vcvtq_f32_u32(vmovl_u16(vget_low_u16(c_hi))), vcvtq_f32_u32(vmovl_high_u16(c_hi)) };
    for (int k = 0; k < 4; k++)
    {
        const float32x4_t w = vreinterpretq_f32_u32(wbits[k]);
        float32x4_t sw = vld1q_f32(ws + 4*k);
        float32x4_t sp = vld1q_f32(ps + 4*k);
        sw += w;
        sp += w * c[k];
        vst1q_f32(ws + 4*k, sw);
        vst1q_f32(ps + 4*k, sp);
    }
}
#endif

// Brings the sliding column sums of one displacement to output row y.
static inline __attribute__((always_inline))
void FUNC(nlmeans_colsum_advance)(uint32_t *colsum,
                                  int cols,
                            const pixel *p1,
                            const pixel *p2,
                                  int bw,
                                  int y,
                                  int init,
                                  int n)
{
    if (init)
    {
        memset(colsum, 0, cols * sizeof(uint32_t));
        for (int k = 0; k < n; k++)
        {
            FUNC(nlmeans_colsum_row)(colsum, cols, p1 + (y+k)*bw, p2 + (y+k)*bw, NULL, NULL);
        }
    }
    else
    {
        FUNC(nlmeans_colsum_row)(colsum, cols,
                                 p1 + (y+n-1)*bw, p2 + (y+n-1)*bw,
                                 p1 + (y  -1)*bw, p2 + (y  -1)*bw);
    }
}

// Equivalent of build_integral + the scalar averaging loop for one displacement
// and one output row y. Patch sums are computed as separable box sums (column
// sums slid down one row at a time, then an n-tap horizontal sum). They equal
// the integral-image patch differences exactly, because both are the same
// integer sum below 2^32. The per-pixel weight lookup and float accumulation
// are unchanged.
static inline __attribute__((always_inline))
void FUNC(nlmeans_row_neon_n)(float *ws,
                                   float *ps,
                                   uint32_t *colsum,
                             const pixel *p1,
                             const pixel *p2,
                             const pixel *cmp_row,
                                   float *wout,
                                   int bw,
                                   int dst_w,
                                   int y,
                                   int init,
                                   int n,
                                   int masked,
                                   int advance,
                                   int x_start,
                             const float *exptable,
                             const uint8_t *exp_bytes,
                             const float  weight_fact_table,
                             const uint64_t diff_max)
{
    const int cols = dst_w + n - 1;

    const int dm_all          = diff_max > UINT32_MAX;
    const uint32x4_t dm       = vdupq_n_u32(dm_all ? UINT32_MAX : (uint32_t)diff_max);
    const uint32x4_t dm_mask  = vdupq_n_u32(dm_all ? UINT32_MAX : 0);
    const uint32x4_t idx_max  = vdupq_n_u32(NLMEANS_EXPSIZE - 1);
    const float32x4_t wft     = vdupq_n_f32(weight_fact_table);

    // !advance: the caller already advanced the column sums and handled the
    // pixels before x_start.
    if (advance)
    {
        FUNC(nlmeans_colsum_advance)(colsum, cols, p1, p2, bw, y, init, n);
    }

    {
        // Same per-pixel operations as the scalar loop below. Rejected lanes
        // get weight +0.0f, which leaves both non-negative sums bit-identical
        // (s + 0 == s, and s + 0 * c == s with or without FMA contraction).
        // The vector accumulation is written as the same expressions as the
        // scalar one so the compiler contracts both the same way.
        int x = x_start;
#if NLMEANS_EXPSIZE == 128
        // 32, then 16 pixels at a time. The exptable lookup is done with byte-plane
        // table lookups (exp_bytes[b][i] is byte b of exptable[i]) and zips
        // that reassemble the exact float bit patterns, instead of four
        // dependent per-lane loads per 4 pixels.
        const uint8x16_t idx_hi_off = vdupq_n_u8(64);
        // 32 pixels at a time: each 4-register table group is loaded once
        // and used for two 16-pixel lookups.
        for (; x + 32 <= dst_w; x += 32)
        {
            const uint8x16_t ia = FUNC(nlmeans_idx16_neon)(colsum + x,      n, masked, dm, dm_mask, idx_max, wft);
            const uint8x16_t ib = FUNC(nlmeans_idx16_neon)(colsum + x + 16, n, masked, dm, dm_mask, idx_max, wft);
            const uint8x16_t ia_hi = vsubq_u8(ia, idx_hi_off);
            const uint8x16_t ib_hi = vsubq_u8(ib, idx_hi_off);
            uint8x16_t ba[4], bb[4];
            for (int k = 0; k < 4; k++)
            {
                const uint8x16x4_t tlo = vld1q_u8_x4(exp_bytes + k*NLMEANS_EXPSIZE);
                ba[k] = vqtbl4q_u8(tlo, ia);
                bb[k] = vqtbl4q_u8(tlo, ib);
                const uint8x16x4_t thi = vld1q_u8_x4(exp_bytes + k*NLMEANS_EXPSIZE + 64);
                ba[k] = vqtbx4q_u8(ba[k], thi, ia_hi);
                bb[k] = vqtbx4q_u8(bb[k], thi, ib_hi);
#if defined(__aarch64__)
                // Scheduling barrier (no code): this plane's lookups complete
                // before the next plane's table loads, so only one 8-register
                // table pair is live instead of the scheduler hoisting all
                // table loads and spilling/reloading them through the stack.
                __asm__ __volatile__("" : "+w"(ba[k]), "+w"(bb[k]) : : "memory");
#endif
            }
            uint32x4_t wa[4], wb[4];
            FUNC(nlmeans_zip_bytes_neon)(ba, wa);
            FUNC(nlmeans_zip_bytes_neon)(bb, wb);
            if (wout)
            {
                for (int k = 0; k < 4; k++)
                {
                    vst1q_f32(wout + x + 4*k,      vreinterpretq_f32_u32(wa[k]));
                    vst1q_f32(wout + x + 16 + 4*k, vreinterpretq_f32_u32(wb[k]));
                }
                continue;
            }
            FUNC(nlmeans_acc16_neon)(ws + x,      ps + x,      cmp_row + x,      wa);
            FUNC(nlmeans_acc16_neon)(ws + x + 16, ps + x + 16, cmp_row + x + 16, wb);
        }
        for (; x + 16 <= dst_w; x += 16)
        {
            const uint8x16_t i8    = FUNC(nlmeans_idx16_neon)(colsum + x, n, masked, dm, dm_mask, idx_max, wft);
            const uint8x16_t i8_hi = vsubq_u8(i8, idx_hi_off);
            uint8x16_t b[4];
            for (int k = 0; k < 4; k++)
            {
                b[k] = vqtbx4q_u8(vqtbl4q_u8(vld1q_u8_x4(exp_bytes + k*NLMEANS_EXPSIZE), i8),
                                  vld1q_u8_x4(exp_bytes + k*NLMEANS_EXPSIZE + 64), i8_hi);
            }
            uint32x4_t wbits[4];
            FUNC(nlmeans_zip_bytes_neon)(b, wbits);
            if (wout)
            {
                for (int k = 0; k < 4; k++)
                {
                    vst1q_f32(wout + x + 4*k, vreinterpretq_f32_u32(wbits[k]));
                }
                continue;
            }
            FUNC(nlmeans_acc16_neon)(ws + x, ps + x, cmp_row + x, wbits);
        }
#endif
        for (; x + 4 <= dst_w; x += 4)
        {
            uint32x4_t d = vld1q_u32(colsum + x);
            for (int j = 1; j < n; j++)
            {
                d = vaddq_u32(d, vld1q_u32(colsum + x + j));
            }
            const uint32x4_t valid = vorrq_u32(vcltq_u32(d, dm), dm_mask);
            const int32x4_t  fidx  = vcvtq_s32_f32(vmulq_f32(vcvtq_f32_u32(d), wft));
            const uint32x4_t idx   = vminq_u32(vreinterpretq_u32_s32(fidx), idx_max);

            float32x4_t w = vdupq_n_f32(0.0f);
            w = vld1q_lane_f32(exptable + vgetq_lane_u32(idx, 0), w, 0);
            w = vld1q_lane_f32(exptable + vgetq_lane_u32(idx, 1), w, 1);
            w = vld1q_lane_f32(exptable + vgetq_lane_u32(idx, 2), w, 2);
            w = vld1q_lane_f32(exptable + vgetq_lane_u32(idx, 3), w, 3);
            w = vreinterpretq_f32_u32(vandq_u32(vreinterpretq_u32_f32(w), valid));
            if (wout)
            {
                vst1q_f32(wout + x, w);
                continue;
            }

            uint32_t c4;
            memcpy(&c4, cmp_row + x, sizeof(c4));
            const uint8x8_t   c8 = vreinterpret_u8_u32(vdup_n_u32(c4));
            const float32x4_t c  = vcvtq_f32_u32(vmovl_u16(vget_low_u16(vmovl_u8(c8))));

            float32x4_t sw = vld1q_f32(ws + x);
            float32x4_t sp = vld1q_f32(ps + x);
            sw += w;
            sp += w * c;
            vst1q_f32(ws + x, sw);
            vst1q_f32(ps + x, sp);
        }
        for (; x < dst_w; x++)
        {
            integral_pixel diff = 0;
            for (int j = 0; j < n; j++)
            {
                diff += colsum[x + j];
            }

            if (wout)
            {
                float weight = 0.0f;
                if (diff < diff_max)
                {
                    const int diffidx = (int)(diff * weight_fact_table);
                    if (diffidx < NLMEANS_EXPSIZE)
                    {
                        weight = exptable[diffidx];
                    }
                }
                wout[x] = weight;
                continue;
            }

            if (diff < diff_max)
            {
                const int diffidx = (int)(diff * weight_fact_table);

                if (diffidx < NLMEANS_EXPSIZE)
                {
                    const float weight = exptable[diffidx];

                    ws[x] += weight;
                    ps[x] += weight * cmp_row[x];
                }
            }
        }
    }
}

// Accumulates one row of precomputed weights (+0.0f where the generic code
// adds nothing, which leaves both non-negative sums bit-identical) with the
// same expressions as the fused path.
static void FUNC(nlmeans_accumulate_w_neon)(float *ws,
                                            float *ps,
                                      const float *wrow,
                                      const pixel *cmp_row,
                                            int dst_w)
{
    int x = 0;
    for (; x + 16 <= dst_w; x += 16)
    {
        const uint8x16_t c16  = vld1q_u8(cmp_row + x);
        const uint16x8_t c_lo = vmovl_u8(vget_low_u8(c16));
        const uint16x8_t c_hi = vmovl_high_u8(c16);
        const float32x4_t c[4] = { vcvtq_f32_u32(vmovl_u16(vget_low_u16(c_lo))), vcvtq_f32_u32(vmovl_high_u16(c_lo)),
                                   vcvtq_f32_u32(vmovl_u16(vget_low_u16(c_hi))), vcvtq_f32_u32(vmovl_high_u16(c_hi)) };
        for (int k = 0; k < 4; k++)
        {
            const float32x4_t w = vld1q_f32(wrow + x + 4*k);
            float32x4_t sw = vld1q_f32(ws + x + 4*k);
            float32x4_t sp = vld1q_f32(ps + x + 4*k);
            sw += w;
            sp += w * c[k];
            vst1q_f32(ws + x + 4*k, sw);
            vst1q_f32(ps + x + 4*k, sp);
        }
    }
    for (; x < dst_w; x++)
    {
        const float weight = wrow[x];
        ws[x] += weight;
        ps[x] += weight * cmp_row[x];
    }
}

// Accumulates cnt consecutive rows of precomputed weights in one pass: the
// row sums are loaded and stored once per 16 pixels instead of once per
// displacement. Each pixel receives the same contributions in the same
// order, with the same expressions as nlmeans_accumulate_w_neon.
static void FUNC(nlmeans_accumulate_wn_neon)(float *ws,
                                             float *ps,
                                       const float * const *wrow,
                                       const pixel * const *cmp_row,
                                             int cnt,
                                             int dst_w)
{
    if (cnt == 1)
    {
        FUNC(nlmeans_accumulate_w_neon)(ws, ps, wrow[0], cmp_row[0], dst_w);
        return;
    }
    int x = 0;
    for (; x + 16 <= dst_w; x += 16)
    {
        float32x4_t sw[4], sp[4];
        for (int k = 0; k < 4; k++)
        {
            sw[k] = vld1q_f32(ws + x + 4*k);
            sp[k] = vld1q_f32(ps + x + 4*k);
        }
        for (int i = 0; i < cnt; i++)
        {
            const uint8x16_t c16  = vld1q_u8(cmp_row[i] + x);
            const uint16x8_t c_lo = vmovl_u8(vget_low_u8(c16));
            const uint16x8_t c_hi = vmovl_high_u8(c16);
            const float32x4_t c[4] = { vcvtq_f32_u32(vmovl_u16(vget_low_u16(c_lo))), vcvtq_f32_u32(vmovl_high_u16(c_lo)),
                                       vcvtq_f32_u32(vmovl_u16(vget_low_u16(c_hi))), vcvtq_f32_u32(vmovl_high_u16(c_hi)) };
            for (int k = 0; k < 4; k++)
            {
                const float32x4_t w = vld1q_f32(wrow[i] + x + 4*k);
                sw[k] += w;
                sp[k] += w * c[k];
            }
        }
        for (int k = 0; k < 4; k++)
        {
            vst1q_f32(ws + x + 4*k, sw[k]);
            vst1q_f32(ps + x + 4*k, sp[k]);
        }
    }
    for (; x < dst_w; x++)
    {
        for (int i = 0; i < cnt; i++)
        {
            const float weight = wrow[i][x];
            ws[x] += weight;
            ps[x] += weight * cmp_row[i][x];
        }
    }
}

// The patch size is a compile-time constant for the common 7x7 case, so the
// horizontal box sum is fully unrolled there.
static void FUNC(nlmeans_row_neon)(float *ws,
                                   float *ps,
                                   uint32_t *colsum,
                             const pixel *p1,
                             const pixel *p2,
                             const pixel *cmp_row,
                                   float *wout,
                                   int bw,
                                   int dst_w,
                                   int y,
                                   int init,
                                   int n,
                             const float *exptable,
                             const uint8_t *exp_bytes,
                             const float  weight_fact_table,
                             const uint64_t diff_max)
{
    // The vector index is (int)((float)diff * weight_fact_table), clamped to
    // NLMEANS_EXPSIZE - 1; every step is monotonic non-decreasing in diff.
    // So if diff_max itself already maps to an index >= NLMEANS_EXPSIZE - 1,
    // every rejected diff (>= diff_max) clamps to that index, whose weight is
    // 0, and the explicit rejection mask is redundant. It is also redundant
    // when diff_max exceeds every uint32 diff.
    const int masked = diff_max <= UINT32_MAX &&
                       !((float)(uint32_t)diff_max * weight_fact_table >= (float)(NLMEANS_EXPSIZE - 1));
    if (n == 7 && !masked)
    {
        FUNC(nlmeans_row_neon_n)(ws, ps, colsum, p1, p2, cmp_row, wout, bw, dst_w, y, init, 7, 0, 1, 0,
                                 exptable, exp_bytes, weight_fact_table, diff_max);
    }
    else if (n == 7)
    {
        FUNC(nlmeans_row_neon_n)(ws, ps, colsum, p1, p2, cmp_row, wout, bw, dst_w, y, init, 7, 1, 1, 0,
                                 exptable, exp_bytes, weight_fact_table, diff_max);
    }
    else
    {
        FUNC(nlmeans_row_neon_n)(ws, ps, colsum, p1, p2, cmp_row, wout, bw, dst_w, y, init, n, 1, 1, 0,
                                 exptable, exp_bytes, weight_fact_table, diff_max);
    }
}

#if NLMEANS_EXPSIZE == 128
// K (2 or 3) consecutive displacements in one pass: all K lookups share each
// byte-plane table load, and the row sums are loaded and stored once.
// Each pixel receives the K contributions in displacement order, with the
// same expressions as nlmeans_acc16_neon. Remaining pixels go through the
// single-displacement code, in the same order.
static inline __attribute__((always_inline))
void FUNC(nlmeans_rowk_neon_n)(float *ws,
                               float *ps,
                               uint32_t * const *cs,
                         const pixel * const *p1,
                         const pixel * const *p2,
                         const pixel * const *cmp,
                               int K,
                               int bw,
                               int dst_w,
                               int y,
                               int init,
                               int n,
                               int masked,
                         const float *exptable,
                         const uint8_t *exp_bytes,
                         const float  weight_fact_table,
                         const uint64_t diff_max)
{
    const int cols = dst_w + n - 1;

    const int dm_all          = diff_max > UINT32_MAX;
    const uint32x4_t dm       = vdupq_n_u32(dm_all ? UINT32_MAX : (uint32_t)diff_max);
    const uint32x4_t dm_mask  = vdupq_n_u32(dm_all ? UINT32_MAX : 0);
    const uint32x4_t idx_max  = vdupq_n_u32(NLMEANS_EXPSIZE - 1);
    const float32x4_t wft     = vdupq_n_f32(weight_fact_table);
    const uint8x16_t idx_hi_off = vdupq_n_u8(64);

    for (int i = 0; i < K; i++)
    {
        FUNC(nlmeans_colsum_advance)(cs[i], cols, p1[i], p2[i], bw, y, init, n);
    }

    int x = 0;
    for (; x + 16 <= dst_w; x += 16)
    {
        uint8x16_t ix[3], ix_hi[3], b[3][4];
        for (int i = 0; i < K; i++)
        {
            ix[i]    = FUNC(nlmeans_idx16_neon)(cs[i] + x, n, masked, dm, dm_mask, idx_max, wft);
            ix_hi[i] = vsubq_u8(ix[i], idx_hi_off);
        }
        for (int k = 0; k < 4; k++)
        {
            const uint8x16x4_t tlo = vld1q_u8_x4(exp_bytes + k*NLMEANS_EXPSIZE);
            for (int i = 0; i < K; i++)
            {
                b[i][k] = vqtbl4q_u8(tlo, ix[i]);
            }
            const uint8x16x4_t thi = vld1q_u8_x4(exp_bytes + k*NLMEANS_EXPSIZE + 64);
            for (int i = 0; i < K; i++)
            {
                b[i][k] = vqtbx4q_u8(b[i][k], thi, ix_hi[i]);
            }
#if defined(__aarch64__)
            // Scheduling barrier (no code), as in nlmeans_row_neon_n
            if (K == 2)
            {
                __asm__ __volatile__("" : "+w"(b[0][k]), "+w"(b[1][k]) : : "memory");
            }
            else
            {
                __asm__ __volatile__("" : "+w"(b[0][k]), "+w"(b[1][k]), "+w"(b[2][k]) : : "memory");
            }
#endif
        }
        uint32x4_t w[3][4];
        float32x4_t c[3][4];
        for (int i = 0; i < K; i++)
        {
            FUNC(nlmeans_zip_bytes_neon)(b[i], w[i]);
            const uint8x16_t c16  = vld1q_u8(cmp[i] + x);
            const uint16x8_t c_lo = vmovl_u8(vget_low_u8(c16));
            const uint16x8_t c_hi = vmovl_high_u8(c16);
            c[i][0] = vcvtq_f32_u32(vmovl_u16(vget_low_u16(c_lo)));
            c[i][1] = vcvtq_f32_u32(vmovl_high_u16(c_lo));
            c[i][2] = vcvtq_f32_u32(vmovl_u16(vget_low_u16(c_hi)));
            c[i][3] = vcvtq_f32_u32(vmovl_high_u16(c_hi));
        }
        for (int k = 0; k < 4; k++)
        {
            float32x4_t sw = vld1q_f32(ws + x + 4*k);
            float32x4_t sp = vld1q_f32(ps + x + 4*k);
            for (int i = 0; i < K; i++)
            {
                const float32x4_t wi = vreinterpretq_f32_u32(w[i][k]);
                sw += wi;
                sp += wi * c[i][k];
            }
            vst1q_f32(ws + x + 4*k, sw);
            vst1q_f32(ps + x + 4*k, sp);
        }
    }
    if (x < dst_w)
    {
        for (int i = 0; i < K; i++)
        {
            FUNC(nlmeans_row_neon_n)(ws, ps, cs[i], p1[i], p2[i], cmp[i], NULL, bw, dst_w, y, init, n, masked, 0, x,
                                     exptable, exp_bytes, weight_fact_table, diff_max);
        }
    }
}

// K must be 2 or 3.
static void FUNC(nlmeans_rowk_neon)(float *ws,
                                    float *ps,
                                    uint32_t * const *cs,
                              const pixel * const *p1,
                              const pixel * const *p2,
                              const pixel * const *cmp,
                                    int K,
                                    int bw,
                                    int dst_w,
                                    int y,
                                    int init,
                                    int n,
                              const float *exptable,
                              const uint8_t *exp_bytes,
                              const float  weight_fact_table,
                              const uint64_t diff_max)
{
    // Same rejection-mask condition as nlmeans_row_neon
    const int masked = diff_max <= UINT32_MAX &&
                       !((float)(uint32_t)diff_max * weight_fact_table >= (float)(NLMEANS_EXPSIZE - 1));
    if (n == 7 && !masked && K == 3)
    {
        FUNC(nlmeans_rowk_neon_n)(ws, ps, cs, p1, p2, cmp, 3, bw, dst_w, y, init, 7, 0,
                                  exptable, exp_bytes, weight_fact_table, diff_max);
    }
    else if (n == 7 && !masked)
    {
        FUNC(nlmeans_rowk_neon_n)(ws, ps, cs, p1, p2, cmp, 2, bw, dst_w, y, init, 7, 0,
                                  exptable, exp_bytes, weight_fact_table, diff_max);
    }
    else if (K == 3)
    {
        FUNC(nlmeans_rowk_neon_n)(ws, ps, cs, p1, p2, cmp, 3, bw, dst_w, y, init, n, 1,
                                  exptable, exp_bytes, weight_fact_table, diff_max);
    }
    else
    {
        FUNC(nlmeans_rowk_neon_n)(ws, ps, cs, p1, p2, cmp, 2, bw, dst_w, y, init, n, 1,
                                  exptable, exp_bytes, weight_fact_table, diff_max);
    }
}

// Accumulates cnt (1..3) queued computed displacements, in order.
static void FUNC(nlmeans_flush_computed_neon)(float *ws,
                                              float *ps,
                                              uint32_t * const *cs,
                                        const pixel * const *p1,
                                        const pixel * const *p2,
                                        const pixel * const *cmp,
                                              int cnt,
                                              int bw,
                                              int dst_w,
                                              int y,
                                              int n,
                                        const float *exptable,
                                        const uint8_t *exp_bytes,
                                        const float  weight_fact_table,
                                        const uint64_t diff_max)
{
    if (cnt == 1)
    {
        FUNC(nlmeans_row_neon)(ws, ps, cs[0], p1[0], p2[0], cmp[0], NULL,
                               bw, dst_w, y, y == 0, n,
                               exptable, exp_bytes, weight_fact_table, diff_max);
        return;
    }
    FUNC(nlmeans_rowk_neon)(ws, ps, cs, p1, p2, cmp, cnt, bw, dst_w, y, y == 0, n,
                            exptable, exp_bytes, weight_fact_table, diff_max);
}
#endif

// Row-major variant of nlmeans_plane. Each output pixel receives exactly the
// same contributions in the same (frame, dy, dx) order as the generic code,
// but all displacements are applied to one row before moving to the next, so
// the pixel sums only need a single L1-resident row instead of a full-frame
// array that is streamed through 17 times. Each displacement keeps its own
// sliding column sums. Prefiltering is done for all frames up front, in the
// same frame order; it only depends on the input frames.
static void FUNC(nlmeans_plane_neon)(Frame *frame,
                                     int slot,
                                     int frame_pool_size,
                                     int prefilter,
                                     int plane,
                                     int nframes,
                                     pixel *dst,
                                     int dst_w,
                                     int dst_s,
                                     int dst_h,
                                     double origin_tune,
                                     int n,
                                     int r,
                               const float *exptable,
                               const float  weight_fact_table,
                               const uint64_t diff_max)
{
    const int r_half = (r-1) /2;
    const int n_half = (n-1) /2;

    const pixel *src = frame[slot].plane[plane].image;
    const int w      = frame[slot].plane[plane].w;
    const int border = frame[slot].plane[plane].border;
    const int bw     = w + 2 * border;
    const int cols   = dst_w + n - 1;

    const pixel *compare[NLMEANS_FRAMES_MAX];
    const pixel *compare_pre[NLMEANS_FRAMES_MAX];
    for (int f = 0; f < nframes; f++)
    {
        Frame *f_frame = &frame[(slot + f) % frame_pool_size];
        FUNC(nlmeans_prefilter)(&f_frame->plane[plane], prefilter);
        compare[f]     = f_frame->plane[plane].image;
        compare_pre[f] = f_frame->plane[plane].image_pre;
    }
    const pixel *src_pre = compare_pre[0];

    // Byte planes of exptable for the table-lookup weight path
    uint8_t exp_bytes[4 * NLMEANS_EXPSIZE];
    for (int i = 0; i < NLMEANS_EXPSIZE; i++)
    {
        uint32_t bits;
        memcpy(&bits, &exptable[i], sizeof(bits));
        for (int k = 0; k < 4; k++)
        {
            exp_bytes[k*NLMEANS_EXPSIZE + i] = (uint8_t)(bits >> (8*k));
        }
    }

    // Weight and pixel sums of the current row as two planar arrays, so the
    // vector accumulation uses plain loads/stores instead of ld2/st2.
    float *ws = malloc(2 * (size_t)dst_w * sizeof(float));
    float *ps = ws + dst_w;
    uint32_t *colsum = malloc((size_t)nframes * r * r * (cols + 2*r_half) * sizeof(uint32_t));

    // Within the current frame (f == 0), opposite displacements have equal
    // patch distances: P(-d)(q) == P(d)(q - d), the same integer sum of the
    // same squared pixel differences, hence the same weight. Weight rows of
    // the "primary" displacements (dy > 0, or dy == 0 and dx > 0) are computed
    // once per row over an extended column range [-r_half, dst_w + r_half) and
    // kept for r_half + 1 rows; the opposite displacement at (y, x) reuses the
    // primary weight at (y + dy, x + dx), which is an earlier or the current row.
    // Accumulation still follows the original (frame, dy, dx) order.
    // The extended rows read up to 2 * r_half + n_half pixels outside the
    // image, so this is only used when the plane border covers that.
    const int sym     = r_half > 0 && 2*r_half + n_half <= border;
    const int wstride = dst_w + 2*r_half;
    const int wrows   = r_half + 1;
    const int nprim   = sym ? (r*r - 1) / 2 : 0;
    float *wring = sym ? malloc((size_t)nprim * wrows * wstride * sizeof(float)) : NULL;
    const float **pend_w = malloc((size_t)r * r * sizeof(*pend_w));
    const pixel **pend_c = malloc((size_t)r * r * sizeof(*pend_c));

    for (int y = sym ? -r_half : 0; y < dst_h; y++)
    {
        if (sym)
        {
            const int slot_w = ((y % wrows) + wrows) % wrows;
            for (int dy = 0; dy <= r_half; dy++)
            {
                for (int dx = -r_half; dx <= r_half; dx++)
                {
                    if (dy == 0 && dx <= 0)
                    {
                        continue;
                    }
                    const int pi = dy == 0 ? dx - 1 : r_half + (dy - 1) * r + dx + r_half;
                    const int disp = (dy + r_half) * r + dx + r_half;
                    FUNC(nlmeans_row_neon)(NULL, NULL,
                                           colsum + (size_t)disp * (cols + 2*r_half),
                                           src_pre        + (-n_half     )*bw - n_half - r_half,
                                           compare_pre[0] + (-n_half + dy)*bw - n_half + dx - r_half,
                                           NULL,
                                           wring + ((size_t)pi * wrows + slot_w) * wstride,
                                           bw, wstride, y, y == -r_half, n,
                                           exptable, exp_bytes, weight_fact_table, diff_max);
                }
            }
            if (y < 0)
            {
                continue;
            }
        }

        memset(ws, 0, 2 * (size_t)dst_w * sizeof(float));

        // Consecutive precomputed-weight displacements are queued and
        // accumulated together, in order, before the next other contribution.
        int npend = 0;
        int cpend = 0;
        uint32_t    *cq_cs[3];
        const pixel *cq_p1[3], *cq_p2[3], *cq_cm[3];
        int disp = 0;
        for (int f = 0; f < nframes; f++)
        {
            for (int dy = -r_half; dy <= r_half; dy++)
            {
                for (int dx = -r_half; dx <= r_half; dx++, disp++)
                {
                    if (npend && (!sym || f != 0 || (dx == 0 && dy == 0)))
                    {
                        FUNC(nlmeans_accumulate_wn_neon)(ws, ps, pend_w, pend_c, npend, dst_w);
                        npend = 0;
                    }
                    const int computed = !(dx == 0 && dy == 0 && f == 0) && !(sym && f == 0);
                    if (cpend && !computed)
                    {
                        FUNC(nlmeans_flush_computed_neon)(ws, ps, cq_cs, cq_p1, cq_p2, cq_cm, cpend,
                                                          bw, dst_w, y, n,
                                                          exptable, exp_bytes, weight_fact_table, diff_max);
                        cpend = 0;
                    }

                    // Apply special weight tuning to origin patch
                    if (dx == 0 && dy == 0 && f == 0)
                    {
                        for (int x = 0; x < dst_w; x++)
                        {
                            ws[x] += origin_tune;
                            ps[x] += origin_tune * src[y*bw + x];
                        }
                        continue;
                    }

                    if (sym && f == 0)
                    {
                        // Primary: own weights at (y, x); opposite: primary's at (y + dy, x + dx)
                        const int prim = dy > 0 || (dy == 0 && dx > 0);
                        const int pdy  = prim ? dy : -dy;
                        const int pdx  = prim ? dx : -dx;
                        const int wy   = prim ? y : y + dy;
                        const int wx   = prim ? 0 : dx;
                        const int pi   = pdy == 0 ? pdx - 1 : r_half + (pdy - 1) * r + pdx + r_half;
                        const int slot_w = ((wy % wrows) + wrows) % wrows;
                        pend_w[npend] = wring + ((size_t)pi * wrows + slot_w) * wstride + r_half + wx;
                        pend_c[npend] = compare[0] + (y+dy)*bw + dx;
                        npend++;
                        continue;
                    }

                    // Computed displacements are processed in consecutive groups of up to 3
                    cq_cs[cpend] = colsum + (size_t)disp * (cols + 2*r_half);
                    cq_p1[cpend] = src_pre        + (-n_half     )*bw - n_half;
                    cq_p2[cpend] = compare_pre[f] + (-n_half + dy)*bw - n_half + dx;
                    cq_cm[cpend] = compare[f] + (y+dy)*bw + dx;
                    if (++cpend == 3)
                    {
                        FUNC(nlmeans_flush_computed_neon)(ws, ps, cq_cs, cq_p1, cq_p2, cq_cm, cpend,
                                                          bw, dst_w, y, n,
                                                          exptable, exp_bytes, weight_fact_table, diff_max);
                        cpend = 0;
                    }
                }
            }
        }
        if (npend)
        {
            FUNC(nlmeans_accumulate_wn_neon)(ws, ps, pend_w, pend_c, npend, dst_w);
        }
        if (cpend)
        {
            FUNC(nlmeans_flush_computed_neon)(ws, ps, cq_cs, cq_p1, cq_p2, cq_cm, cpend,
                                              bw, dst_w, y, n,
                                              exptable, exp_bytes, weight_fact_table, diff_max);
        }

        // Copy row without border. The vector part does the same IEEE
        // division, the same truncating float -> int32 conversion and keeps
        // the low 8 bits, as the scalar code does for the [0, 255] range
        // (and 0 for NaN) of a weighted average of 8-bit pixels.
        pixel result;
        int x = 0;
        for (; x + 16 <= dst_w; x += 16)
        {
            int32x4_t q[4];
            for (int k = 0; k < 4; k++)
            {
                q[k] = vcvtq_s32_f32(vdivq_f32(vld1q_f32(ps + x + 4*k), vld1q_f32(ws + x + 4*k)));
            }
            const uint16x8_t lo = vcombine_u16(vmovn_u32(vreinterpretq_u32_s32(q[0])), vmovn_u32(vreinterpretq_u32_s32(q[1])));
            const uint16x8_t hi = vcombine_u16(vmovn_u32(vreinterpretq_u32_s32(q[2])), vmovn_u32(vreinterpretq_u32_s32(q[3])));
            const uint8x16_t r8 = vcombine_u8(vmovn_u16(lo), vmovn_u16(hi));
            const uint8x16_t s8 = vld1q_u8(src + y*bw + x);
            vst1q_u8(dst + y*dst_s + x, vbslq_u8(vceqzq_u8(r8), s8, r8));
        }
        for (; x < dst_w; x++)
        {
            result = (pixel)(ps[x] / ws[x]);
            *(dst + y*dst_s + x) = result ? result : *(src + y*bw + x);
        }
    }

    free(ws);
    free(colsum);
    free(wring);
    free(pend_w);
    free(pend_c);
}
#endif

static void FUNC(nlmeans_plane)(NLMeansFunctions *functions,
                                Frame *frame,
                                int slot,
                                int frame_pool_size,
                                int prefilter,
                                int plane,
                                int nframes,
                                void *in_dst,
                                int dst_w,
                                int dst_s,
                                int dst_h,
                                double origin_tune,
                                int n,
                                int r,
                          const float *exptable,
                          const float  weight_fact_table,
                          const uint64_t diff_max)
{
    pixel *dst = in_dst;
    const int r_half = (r-1) /2;

#if defined(NLMEANS_NEON_AVERAGE) && BIT_DEPTH == 8
    FUNC(nlmeans_plane_neon)(frame, slot, frame_pool_size, prefilter, plane, nframes,
                             dst, dst_w, dst_s, dst_h, origin_tune, n, r,
                             exptable, weight_fact_table, diff_max);
    return;
#endif

    // Source image
    const pixel *src = frame[slot].plane[plane].image;
    const pixel *src_pre;
    const int w      = frame[slot].plane[plane].w;
    const int border = frame[slot].plane[plane].border;
    const int bw     = w + 2 * border;

    // Allocate temporary pixel sums
    struct PixelSum *tmp_data = calloc(dst_w * dst_h, sizeof(struct PixelSum));

    // Allocate integral image
    const int integral_stride    = ((dst_w + n + 15) / 16 * 16) + 2 * 16;
    integral_pixel* const integral_mem = calloc(integral_stride * (dst_h + n + 1), sizeof(integral_pixel));
    integral_pixel* const integral     = integral_mem + integral_stride + 16;

    // Iterate through available frames; temporal neighbors wrap around the buffer pool
    for (int f = 0; f < nframes; f++)
    {
        Frame *f_frame = &frame[(slot + f) % frame_pool_size];

        FUNC(nlmeans_prefilter)(&f_frame->plane[plane], prefilter);

        // Compare image
        const pixel *compare     = f_frame->plane[plane].image;
        const pixel *compare_pre = f_frame->plane[plane].image_pre;

        // Prefiltered source image; buffer is allocated lazily
        if (f == 0)
        {
            src_pre = f_frame->plane[plane].image_pre;
        }

        // Iterate through all displacements
        for (int dy = -r_half; dy <= r_half; dy++)
        {
            for (int dx = -r_half; dx <= r_half; dx++)
            {

                // Apply special weight tuning to origin patch
                if (dx == 0 && dy == 0 && f == 0)
                {
                    for (int y = 0; y < dst_h; y++)
                    {
                        for (int x = 0; x < dst_w; x++)
                        {
                            tmp_data[y*dst_w + x].weight_sum += origin_tune;
                            tmp_data[y*dst_w + x].pixel_sum  += origin_tune * src[y*bw + x];
                        }
                    }
                    continue;
                }

                // Build integral
                functions->build_integral(integral,
                                          integral_stride,
                                          src,
                                          src_pre,
                                          compare,
                                          compare_pre,
                                          w,
                                          border,
                                          dst_w,
                                          dst_h,
                                          dx,
                                          dy,
                                          n);

                // Average displacement
                for (int y = 0; y < dst_h; y++)
                {
                    const integral_pixel *integral_ptr1 = integral + (y  -1)*integral_stride - 1;
                    const integral_pixel *integral_ptr2 = integral + (y+n-1)*integral_stride - 1;

                    for (int x = 0; x < dst_w; x++)
                    {

                        // Difference between patches
                        const integral_pixel diff = (integral_pixel)(integral_ptr2[n] - integral_ptr2[0] - integral_ptr1[n] + integral_ptr1[0]);

                        // Sum pixel with weight
                        if (diff < diff_max)
                        {
                            const int diffidx = (int)(diff * weight_fact_table);

                            if (diffidx < NLMEANS_EXPSIZE)
                            {
                                //float weight = exp(-diff*weightFact);
                                const float weight = exptable[diffidx];

                                tmp_data[y*dst_w + x].weight_sum += weight;
                                tmp_data[y*dst_w + x].pixel_sum  += weight * compare[(y+dy)*bw + x + dx];
                            }
                        }

                        integral_ptr1++;
                        integral_ptr2++;
                    }
                }
            }
        }
    }

    // Copy image without border
    pixel result;
    for (int y = 0; y < dst_h; y++)
    {
        for (int x = 0; x < dst_w; x++)
        {
            result = (pixel)(tmp_data[y*dst_w + x].pixel_sum / tmp_data[y*dst_w + x].weight_sum);
            *(dst + y*dst_s + x) = result ? result : *(src + y*bw + x);
        }
    }

    free(tmp_data);
    free(integral_mem);
}

#undef pixel_2
#undef pixel
#undef FUNC

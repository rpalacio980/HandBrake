#!/usr/bin/env python3
"""Differential gamma-kernel check against a pinned scalar reference.

Use --simde on non-ARM hosts with libsimde-dev, or --target with a Clang
cross-compiler to check ARM64 code generation without running a binary.
"""

import argparse
from pathlib import Path
import re
import subprocess
import tempfile


REFERENCE = "bf63cdcf3b23dd3958bece421607ae6673f39add"
TEMPLATE = "libhb/templates/comb_detect_template.c"


def function(source, name, occurrence=0):
    matches = list(re.finditer(r"static\s+(?:inline\s+)?\w+\s+FUNC\(" + name + r"\)", source))
    start = matches[occurrence].start()
    opening = source.index("{", matches[occurrence].end())
    depth = 1
    end = opening + 1
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    return source[start:end]


DECLARATIONS = r"""
#include <stdint.h>
extern double fabs(double);
extern void *memset(void *, int, __SIZE_TYPE__);
typedef struct {
    uint8_t *data;
    int stride, width, height;
} plane;
typedef struct { plane plane[1]; } hb_buffer_t;
typedef struct {
    float gamma_motion_threshold, gamma_spatial_threshold, gamma_spatial_threshold6;
    int bps, force_exaustive_check;
    float *gamma_lut;
    hb_buffer_t *ref[3], *mask;
} hb_filter_private_t;
"""


TEST = r"""
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

static uint32_t state = 1234567;
static unsigned random_pixel(void)
{
    state = state * 1664525u + 1013904223u;
    return state;
}

static int check(int width, int height, int depth, int pattern, int motion,
                 int exhaustive, int start, int stop)
{
    const int bps = depth > 8 ? 2 : 1;
    const int maximum = (1 << depth) - 1;
    const int mask_stride = width + 11;
    const size_t mask_size = (size_t)mask_stride * height;
    hb_buffer_t frames[3] = {0}, expected = {0}, actual = {0};
    hb_filter_private_t pv = {0};
    pv.bps = bps;
    pv.force_exaustive_check = exhaustive;
    pv.gamma_motion_threshold = motion ? 6.0f / maximum : 0;
    pv.gamma_spatial_threshold = 6.0f / maximum;
    pv.gamma_spatial_threshold6 = 6 * pv.gamma_spatial_threshold;
    pv.gamma_lut = malloc((maximum + 1) * sizeof(float));
    for (int i = 0; i <= maximum; i++)
        pv.gamma_lut[i] = pow((float)i / maximum, 2.2f);
    for (int frame = 0; frame < 3; frame++)
    {
        const int stride = width + 8 + frame * 3;
        frames[frame].plane[0] = (plane){calloc((size_t)stride * height, bps), stride * bps, width, height};
        pv.ref[frame] = &frames[frame];
        for (int y = 0; y < height; y++)
            for (int x = 0; x < width; x++)
            {
                unsigned value;
                switch (pattern)
                {
                    case 0: value = random_pixel() & maximum; break;
                    case 1: value = maximum / 2; break;
                    case 2: value = (y & 1) ? maximum : 0; break;
                    case 3: value = (y % 5 < 2) ? maximum / 2 : ((y & 1) ? maximum : 0); break;
                    default: value = ((x + y + frame) % 3 == 0) ? maximum : 0; break;
                }
                if (pattern == 4 && frame != 1)
                {
                    const int cur_stride = frames[1].plane[0].stride / bps;
                    if (frame == 2)
                        value = bps == 1 ? frames[1].plane[0].data[y * cur_stride + x]
                            : ((uint16_t *)frames[1].plane[0].data)[y * cur_stride + x];
                }
                if (bps == 1) frames[frame].plane[0].data[y * stride + x] = value;
                else ((uint16_t *)frames[frame].plane[0].data)[y * stride + x] = value;
            }
    }
    if (pattern == 4)
        for (int y = 0; y < height; y++)
            memcpy(frames[0].plane[0].data + y * frames[0].plane[0].stride,
                   frames[1].plane[0].data + y * frames[1].plane[0].stride, width * bps);
    expected.plane[0] = (plane){malloc(mask_size), mask_stride, width, height};
    actual.plane[0] = (plane){malloc(mask_size), mask_stride, width, height};
    memset(expected.plane[0].data, 0x5a, mask_size);
    memset(actual.plane[0].data, 0x5a, mask_size);
    pv.mask = &expected;
    if (bps == 1) reference_gamma_8(&pv, start, stop);
    else reference_gamma_16(&pv, start, stop);
    pv.mask = &actual;
    if (bps == 1) candidate_gamma_8(&pv, start, stop);
    else candidate_gamma_16(&pv, start, stop);
    int mismatch = memcmp(expected.plane[0].data, actual.plane[0].data, mask_size);
    if (mismatch)
        fprintf(stderr, "Mismatch: width=%d height=%d depth=%d pattern=%d motion=%d exhaustive=%d segment=%d..%d\n",
                width, height, depth, pattern, motion, exhaustive, start, stop);
    free(pv.gamma_lut);
    for (int i = 0; i < 3; i++) free(frames[i].plane[0].data);
    free(expected.plane[0].data);
    free(actual.plane[0].data);
    return mismatch != 0;
}

int main(void)
{
    const int widths[] = {0, 1, 3, 4, 7, 8, 9, 15, 16, 17, 31, 32, 33, 67, 1920};
    const int depths[] = {8, 10, 12, 16};
    const int segments[][2] = {{0, 19}, {2, 17}, {4, 11}, {11, 17}, {2, 2}, {18, 19}};
    int cases = 0;
    for (unsigned w = 0; w < sizeof(widths) / sizeof(widths[0]); w++)
        for (unsigned d = 0; d < sizeof(depths) / sizeof(depths[0]); d++)
            for (int pattern = 0; pattern < 5; pattern++)
                for (int motion = 0; motion < 2; motion++)
                    for (int exhaustive = 0; exhaustive < 2; exhaustive++)
                        for (unsigned s = 0; s < sizeof(segments) / sizeof(segments[0]); s++)
                        {
                            if (check(widths[w], 19, depths[d], pattern, motion, exhaustive,
                                      segments[s][0], segments[s][1])) return 1;
                            cases++;
                        }
    printf("%d gamma mask comparisons passed\n", cases);
    return 0;
}
"""


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--compiler", default="cc")
    parser.add_argument("--reference", default=REFERENCE)
    parser.add_argument("--reference-repo", type=Path)
    parser.add_argument("--simde", action="store_true")
    parser.add_argument("--target")
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[1]
    current = (root / TEMPLATE).read_text()
    baseline = subprocess.check_output(["git", "show", f"{args.reference}:{TEMPLATE}"],
                                      cwd=args.reference_repo or root, text=True)
    if args.simde and args.target:
        parser.error("--simde and --target are mutually exclusive")
    include = "#define SIMDE_ENABLE_NATIVE_ALIASES\n#include <simde/arm/neon.h>\n" if args.simde else "#include <arm_neon.h>\n"
    code = DECLARATIONS + include
    for bits in (8, 16):
        helper = function(current, "load_gamma4")
        candidate = function(current, "detect_gamma_combed_segment")
        reference = function(baseline, "detect_gamma_combed_segment", -1)
        replace = lambda text: text.replace("FUNC(load_gamma4)", f"candidate_load_gamma4_{bits}").replace(
            "FUNC(detect_gamma_combed_segment)", f"candidate_gamma_{bits}")
        code += f"\n#define pixel uint{bits}_t\n" + replace(helper) + "\n" + replace(candidate) + "\n"
        code += reference.replace("FUNC(detect_gamma_combed_segment)", f"reference_gamma_{bits}") + "\n#undef pixel\n"
        if args.target:
            for prefix in ("candidate", "reference"):
                code += (f"\nvoid {prefix}_check_{bits}(hb_filter_private_t *pv, int start, int stop)"
                         f" {{ {prefix}_gamma_{bits}(pv, start, stop); }}\n")
    with tempfile.TemporaryDirectory() as directory:
        path = Path(directory)
        source = path / "gamma.c"
        output = path / ("gamma.o" if args.target else "gamma-test")
        source.write_text(code if args.target else code + TEST)
        command = [args.compiler, "-O2", "-ffp-contract=off", "-Wall", "-Wextra", str(source), "-o", str(output)]
        if args.target:
            command += ["-target", args.target, "-ffreestanding", "-c"]
        else:
            command += ["-fsanitize=address,undefined", "-fno-omit-frame-pointer", "-lm"]
        subprocess.run(command, check=True)
        if args.target:
            print(f"Gamma kernels compiled for {args.target}")
        else:
            subprocess.run([str(output)], check=True)


if __name__ == "__main__":
    main()

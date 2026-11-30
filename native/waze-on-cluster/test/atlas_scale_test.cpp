// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Robert Nisipeanu
/* Host test of AtlasScaler (atlas_scale.h): sizes, flat planes stay flat and
 * U, V and Y never mix, a 2:1 scale is the exact 2x2 average, non-integer
 * ratios keep a gradient's mean, rounding to level bits, refusals, a crop
 * (exact 1:1, scaled as the part cut out first), and the time a 1088x480
 * frame takes to scale to the HUD's sizes. */
#include <poll.h>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <vector>

#include "atlas_scale.h"
#include "yuv_atlas.h"

using namespace woc;

static int failures;
static void ok(const char *name, bool cond)
{
    std::printf("%-4s %s\n", cond ? "ok" : "FAIL", name);
    if (!cond) failures++;
}

static std::vector<uint8_t> atlas(uint32_t w, uint32_t h, uint8_t y, uint8_t u, uint8_t v)
{
    std::vector<uint8_t> a((size_t)w * crk::atlas_height(h));
    for (uint32_t r = 0; r < h; r++)
        for (uint32_t c = 0; c < w; c++) a[(size_t)r * w + c] = y;
    for (uint32_t r = 0; r < h / 2; r++)
        for (uint32_t c = 0; c < w / 2; c++) {
            a[(size_t)(h + r) * w + c] = u;
            a[(size_t)(h + r) * w + w / 2 + c] = v;
        }
    return a;
}

int main()
{
    AtlasScaler s;
    std::vector<uint8_t> out;

    ok("refuses odd, upscaled or empty sizes",
       !s.configure(1088, 480, 453, 200, 0) && !s.configure(1088, 480, 1200, 200, 0) &&
           !s.configure(1088, 480, 452, 482, 0) && !s.configure(0, 480, 452, 200, 0));
    ok("1088x480 -> 452x200", s.configure(1088, 480, 452, 200, 0) && s.dst_bytes() == 452u * 300);

    const std::vector<uint8_t> flat = atlas(1088, 480, 200, 60, 180);
    s.scale(flat.data(), &out);
    bool flat_ok = out.size() == 452u * 300;
    for (uint32_t r = 0; r < 200 && flat_ok; r++)
        for (uint32_t c = 0; c < 452; c++) flat_ok = flat_ok && out[(size_t)r * 452 + c] == 200;
    for (uint32_t r = 0; r < 100 && flat_ok; r++)
        for (uint32_t c = 0; c < 226; c++)
            flat_ok = flat_ok && out[(size_t)(200 + r) * 452 + c] == 60 && out[(size_t)(200 + r) * 452 + 226 + c] == 180;
    ok("flat Y, U and V stay exact: the planes never mix", flat_ok);

    /* 2:1 is the 2x2 average */
    std::vector<uint8_t> g((size_t)8 * crk::atlas_height(8), 128);
    for (uint32_t r = 0; r < 8; r++)
        for (uint32_t c = 0; c < 8; c++) g[r * 8 + c] = (uint8_t)(r * 30 + c * 3);
    AtlasScaler h;
    ok("8x8 -> 4x4", h.configure(8, 8, 4, 4, 0));
    h.scale(g.data(), &out);
    bool avg = true;
    for (uint32_t r = 0; r < 4; r++)
        for (uint32_t c = 0; c < 4; c++) {
            const int want = (int)std::lround((g[(2 * r) * 8 + 2 * c] + g[(2 * r) * 8 + 2 * c + 1] + g[(2 * r + 1) * 8 + 2 * c] +
                                               g[(2 * r + 1) * 8 + 2 * c + 1]) / 4.0);
            avg = avg && std::abs((int)out[r * 4 + c] - want) <= 1;
        }
    ok("2:1 is the 2x2 average (within rounding)", avg);

    /* a horizontal ramp at 1088 -> 452 keeps its mean and stays monotonic */
    std::vector<uint8_t> ramp = atlas(1088, 480, 0, 128, 128);
    for (uint32_t r = 0; r < 480; r++)
        for (uint32_t c = 0; c < 1088; c++) ramp[(size_t)r * 1088 + c] = (uint8_t)(c * 255 / 1087);
    s.scale(ramp.data(), &out);
    double ms = 0, md = 0;
    bool mono = true;
    for (uint32_t c = 0; c < 1088; c++) ms += ramp[c];
    for (uint32_t c = 0; c < 452; c++) {
        md += out[c];
        if (c) mono = mono && out[c] >= out[c - 1];
    }
    ok("a ramp keeps its mean and order at 2.41:1", std::fabs(ms / 1088 - md / 452) < 0.6 && mono);

    AtlasScaler rb;
    rb.configure(1088, 480, 452, 200, 2);
    rb.scale(ramp.data(), &out);
    bool rounded = true;
    for (uint8_t b : out) rounded = rounded && (b % 4 == 0 || b == 255);
    ok("level bits: values rounded to multiples of 4 (255 kept)", rounded);

    ok("same size is allowed (a plain copy)", h.configure(8, 8, 8, 8, 0));
    h.scale(g.data(), &out);
    ok("and copies exactly", out == g);

    {
        /* rounded corners: a white frame, its corners black (Y 16, U and V
         * 128), the edges' middles and the inside untouched */
        AtlasScaler rc;
        rc.configure(1088, 480, 452, 200, 0);
        rc.set_corner_radius(16);
        std::vector<uint8_t> white(1088 * 720, 235);
        for (size_t i = 1088 * 480; i < white.size(); i++) white[i] = 200;
        rc.scale(white.data(), &out);
        const uint8_t *y = out.data(), *u = y + 452 * 200;
        ok("corners: the four corner pixels black", y[0] == 16 && y[451] == 16 && y[199 * 452] == 16 && y[199 * 452 + 451] == 16);
        ok("corners: the chroma corner neutral", u[0] == 128 && u[99 * 452 + 225] == 128);
        ok("corners: the edges' middles and the inside untouched", y[226] == 235 && y[100 * 452] == 235 && y[100 * 452 + 226] == 235 &&
                                                                       y[16 * 452 + 16] == 235);
        bool aa = false;
        for (uint32_t x = 0; x < 16; x++) aa = aa || (y[x] > 16 && y[x] < 235);
        ok("corners: anti-aliased along the curve", aa);
        rc.set_corner_radius(0);
        rc.scale(white.data(), &out);
        ok("radius 0: square again", out[0] == 235);
    }

    {
        /* black background: a night map (navy field Y 60, a road Y 120, a
         * label Y 220): the field goes black with neutral chroma, the road
         * and label stay; a day map (field Y 200) is left alone */
        std::vector<uint8_t> night(1088 * 720, 60);
        for (size_t i = 1088 * 480; i < night.size(); i++) night[i] = (i % 2) ? 150 : 110;   /* bluish U, V */
        for (uint32_t r = 200; r < 240; r++)
            for (uint32_t c = 0; c < 1088; c++) night[r * 1088 + c] = 120;
        for (uint32_t r = 300; r < 320; r++)
            for (uint32_t c = 500; c < 600; c++) night[r * 1088 + c] = 220;
        AtlasScaler kb;
        kb.configure(1088, 480, 452, 200, 0);
        kb.set_black_background(true);
        kb.scale(night.data(), &out);
        const uint8_t *y = out.data(), *u = y + 452 * 200;
        ok("black background: the navy field black", y[20 * 452 + 20] == 16 && kb.background() / 16 == 60);
        ok("black background: its chroma neutral", u[5 * 452 + 5] == 128);
        ok("black background: the road kept", y[91 * 452 + 100] == 120);
        ok("black background: the label kept", y[129 * 452 + 228] == 220);
        /* a park: a dark green block (Y about the field's, U a little below
         * neutral, V well below) on the night field - kept, chroma and all;
         * and a frame mostly park doesn't make the park the background */
        std::vector<uint8_t> park = night;
        for (uint32_t r = 40; r < 120; r++)
            for (uint32_t c = 100; c < 400; c++) park[r * 1088 + c] = 62;
        for (uint32_t r = 20; r < 60; r++)
            for (uint32_t c = 50; c < 200; c++) { park[1088 * 480 + r * 1088 + c] = 124; park[1088 * 480 + r * 1088 + 544 + c] = 116; }
        AtlasScaler kp;
        kp.configure(1088, 480, 452, 200, 0);
        kp.set_black_background(true);
        kp.scale(park.data(), &out);
        const uint8_t *py = out.data(), *pu = py + 452 * 200, *pv = pu + 226;
        ok("black background: a green park kept (luma and chroma)", py[33 * 452 + 100] == 62 && pu[16 * 452 + 50] < 128 && pv[16 * 452 + 50] < 122);
        ok("black background: the navy field still black beside the park", py[150 * 452 + 300] == 16);
        std::vector<uint8_t> parks(1088 * 720, 62);
        for (size_t r = 0; r < 240; r++)
            for (size_t c = 0; c < 544; c++) { parks[1088 * 480 + r * 1088 + c] = 124; parks[1088 * 480 + r * 1088 + 544 + c] = 116; }
        for (uint32_t r = 400; r < 480; r++)
            for (uint32_t c = 0; c < 1088; c++) parks[r * 1088 + c] = 40;
        for (size_t r = 200; r < 240; r++)
            for (size_t c = 0; c < 544; c++) { parks[1088 * 480 + r * 1088 + c] = 140; parks[1088 * 480 + r * 1088 + 544 + c] = 124; }
        AtlasScaler km;
        km.configure(1088, 480, 452, 200, 0);
        km.set_black_background(true);
        km.scale(parks.data(), &out);
        ok("black background: a frame mostly park keeps the park (not taken for the field)", out[50 * 452 + 200] == 62 && km.background() / 16 == 40);
        std::vector<uint8_t> day(1088 * 720, 200);
        for (size_t i = 1088 * 480; i < day.size(); i++) day[i] = 128;
        AtlasScaler kd;
        kd.configure(1088, 480, 452, 200, 0);
        kd.set_black_background(true);
        kd.scale(day.data(), &out);
        ok("black background: a day map left alone", out[20 * 452 + 20] == 200);

        /* combined night keying + rounded corners + level rounding */
        AtlasScaler kc;
        kc.configure(1088, 480, 452, 200, 2);
        kc.set_black_background(true);
        kc.set_corner_radius(16);
        kc.scale(park.data(), &out);
        bool all_rounded = true;
        for (uint8_t b : out) all_rounded = all_rounded && (b % 4 == 0 || b == 255);
        ok("black background + corners + level_bits: every byte rounded and corners black",
           all_rounded && out[0] == 16 && out[150 * 452 + 300] == 16 && out[91 * 452 + 100] == 120);
    }

    {
        /* ScaleWorker: eventfd/pipe wakeup becomes readable on completion and drains on take(). */
        ScaleWorker w;
        ok("ScaleWorker: exposes wakeup fd", w.done_fd() >= 0);
        ScaleShape sh;
        sh.w = 1088; sh.h = 480; sh.dw = 452; sh.dh = 200; sh.level_bits = 2; sh.radius = 16; sh.black = true;
        std::vector<uint8_t> in = ramp, scaled;
        ok("ScaleWorker: submit accepted", w.submit(&in, 7, sh));
        struct pollfd pfd = {w.done_fd(), POLLIN, 0};
        const int pr = ::poll(&pfd, 1, 2000);
        ok("ScaleWorker: done_fd readable when scaling completes", pr == 1 && (pfd.revents & POLLIN) != 0);
        uint64_t sid = 0;
        ok("ScaleWorker: take succeeds", w.take(&scaled, &sid, sh, &in) && sid == 7 && scaled.size() == 452u * 300);
        pfd.revents = 0;
        ok("ScaleWorker: done_fd drained after take", ::poll(&pfd, 1, 0) == 0 && w.idle());
    }

    {
        /* a crop (a host's part of the map): 1:1 it is exactly that part,
         * Y and both chroma planes; scaled, it is the scale of that part
         * cut out first */
        std::vector<uint8_t> f(1088 * 720);
        for (size_t i = 0; i < f.size(); i++)
            f[i] = (uint8_t)((i * 7 + i / 1088 * 3) & 0xff);
        AtlasScaler cs;
        ok("crop: refused odd, outside the frame, or smaller than the output",
           !cs.configure(1088, 480, 560, 400, 0, 263, 40, 560, 400) &&
               !cs.configure(1088, 480, 560, 400, 0, 600, 40, 560, 400) &&
               !cs.configure(1088, 480, 564, 400, 0, 264, 40, 560, 400));
        ok("crop: 560x400 at 264,40, 1:1", cs.configure(1088, 480, 560, 400, 0, 264, 40, 560, 400) &&
                                               cs.dst_bytes() == 560u * 600);
        cs.scale(f.data(), &out);
        std::vector<uint8_t> cut(560 * 600);
        for (uint32_t r = 0; r < 400; r++)
            for (uint32_t c = 0; c < 560; c++) cut[r * 560 + c] = f[(r + 40) * 1088 + 264 + c];
        for (uint32_t r = 0; r < 200; r++)
            for (uint32_t c = 0; c < 280; c++) {
                cut[(400 + r) * 560 + c] = f[(480 + 20 + r) * 1088 + 132 + c];
                cut[(400 + r) * 560 + 280 + c] = f[(480 + 20 + r) * 1088 + 544 + 132 + c];
            }
        ok("crop: 1:1 is exactly that part of Y, U and V", out == cut);
        AtlasScaler half, whole;
        half.configure(1088, 480, 280, 200, 0, 264, 40, 560, 400);
        whole.configure(560, 400, 280, 200, 0);
        std::vector<uint8_t> a, b;
        half.scale(f.data(), &a);
        whole.scale(cut.data(), &b);
        ok("crop: scaled is the scale of the part cut out", a == b);
    }

    {
        /* Bit-exact check of SIMD downscale (both 4-tap and 8-tap horizontal +
         * vertical) and key_background (mixed dark, ramp, bright, green, with
         * level_bits rounding) against scalar reference math. */
        auto ref_plane = [](const uint8_t *src, uint32_t sw, uint32_t sp, uint32_t sh, uint8_t *dst, uint32_t dw,
                            uint32_t dp, uint32_t dh) {
            const uint32_t kOne = 1u << 12;
            auto build_axis = [&](uint32_t s, uint32_t d, std::vector<uint32_t> &first, std::vector<uint32_t> &count,
                                  std::vector<uint32_t> &offset, std::vector<uint16_t> &weight) {
                first.assign(d, 0); count.assign(d, 0); offset.assign(d, 0); weight.clear();
                for (uint32_t i = 0; i < d; i++) {
                    const uint64_t a = (uint64_t)i * s, b = (uint64_t)(i + 1) * s;
                    const uint32_t s0 = (uint32_t)(a / d), s1 = (uint32_t)((b + d - 1) / d);
                    first[i] = s0; count[i] = s1 - s0; offset[i] = (uint32_t)weight.size();
                    uint32_t sum = 0;
                    for (uint32_t p = s0; p < s1; p++) {
                        const uint64_t lo = (uint64_t)p * d > a ? (uint64_t)p * d : a;
                        const uint64_t hi = (uint64_t)(p + 1) * d < b ? (uint64_t)(p + 1) * d : b;
                        const uint32_t wgt = (uint32_t)(((hi - lo) * kOne + s / 2) / s);
                        weight.push_back((uint16_t)wgt);
                        sum += wgt;
                    }
                    uint32_t big = offset[i];
                    for (uint32_t k = offset[i]; k < offset[i] + count[i]; k++)
                        if (weight[k] > weight[big]) big = k;
                    weight[big] = (uint16_t)(weight[big] + (int32_t)kOne - (int32_t)sum);
                }
            };
            std::vector<uint32_t> xf, xc, xo, yf, yc, yo;
            std::vector<uint16_t> xw, yw;
            build_axis(sw, dw, xf, xc, xo, xw);
            build_axis(sh, dh, yf, yc, yo, yw);
            std::vector<uint16_t> tmp((size_t)sh * dw);
            for (uint32_t r = 0; r < sh; r++)
                for (uint32_t i = 0; i < dw; i++) {
                    uint32_t a = 0;
                    for (uint32_t k = 0; k < xc[i]; k++)
                        a += (uint32_t)src[(size_t)r * sp + xf[i] + k] * xw[xo[i] + k];
                    tmp[(size_t)r * dw + i] = (uint16_t)((a + 8) >> 4);
                }
            for (uint32_t j = 0; j < dh; j++)
                for (uint32_t i = 0; i < dw; i++) {
                    uint32_t a = 1u << 19;
                    for (uint32_t k = 0; k < yc[j]; k++)
                        a += (uint32_t)tmp[(size_t)(yf[j] + k) * dw + i] * yw[yo[j] + k];
                    const uint32_t v = a >> 20;
                    dst[(size_t)j * dp + i] = (uint8_t)(v > 255 ? 255 : v);
                }
        };
        auto ref_key = [](uint8_t *d, uint32_t dw, uint32_t dh, unsigned bits) {
            uint8_t rlut[256];
            for (int v = 0; v < 256; v++) rlut[v] = (uint8_t)v;
            if (bits) crk::round_levels(rlut, rlut, 256, bits);
            const size_t n = (size_t)dw * dh;
            const uint32_t half_w = dw >> 1;
            const uint8_t *cu = d + n;
            uint32_t hist[256] = {0};
            for (uint32_t y = 0; y < dh; y++)
                for (uint32_t x = 0; x < dw; x += 3) {
                    const uint32_t cx = x >> 1;
                    const uint8_t u = cu[(size_t)(y >> 1) * dw + cx], v = cu[(size_t)(y >> 1) * dw + half_w + cx];
                    if (!(v - 128 <= -6 && u - 128 <= 2)) hist[d[(size_t)y * dw + x]]++;
                }
            int mode = 0;
            for (int v = 1; v < 256; v++) if (hist[v] > hist[mode]) mode = v;
            const int bg = mode;
            uint16_t k[256];
            uint8_t y_lut[256];
            for (int v = 0; v < 256; v++) {
                const int over = v - bg - 8;
                const uint16_t kv = (uint16_t)(over <= 0 ? 0 : over >= 28 ? 256 : over * 256 / 28);
                k[v] = kv;
                const uint8_t yv = (uint8_t)(16 + ((v - 16) * (int)kv) / 256);
                y_lut[v] = bits ? rlut[yv] : yv;
            }
            uint8_t *u = d + n, *v = u + half_w;
            for (uint32_t y = 0; y < dh; y += 2) {
                uint8_t *p0 = d + (size_t)y * dw, *p1 = p0 + dw;
                uint8_t *ur = u + (size_t)(y >> 1) * dw, *vr = v + (size_t)(y >> 1) * dw;
                for (uint32_t x = 0, cx = 0; x < dw; x += 2, cx++) {
                    const uint8_t uc = ur[cx], vc = vr[cx];
                    if (vc - 128 <= -6 && uc - 128 <= 2) {
                        if (bits) {
                            p0[x] = rlut[p0[x]]; p0[x + 1] = rlut[p0[x + 1]];
                            p1[x] = rlut[p1[x]]; p1[x + 1] = rlut[p1[x + 1]];
                            ur[cx] = rlut[uc]; vr[cx] = rlut[vc];
                        }
                        continue;
                    }
                    const uint8_t y0 = p0[x], y1 = p0[x + 1], y2 = p1[x], y3 = p1[x + 1];
                    p0[x] = y_lut[y0]; p0[x + 1] = y_lut[y1]; p1[x] = y_lut[y2]; p1[x + 1] = y_lut[y3];
                    uint32_t kc = std::max(std::max(k[y0], k[y1]), std::max(k[y2], k[y3]));
                    if (kc >= 256) {
                        if (bits) { ur[cx] = rlut[uc]; vr[cx] = rlut[vc]; }
                        continue;
                    }
                    const uint8_t nu = (uint8_t)(128 + ((int)uc - 128) * (int)kc / 256);
                    const uint8_t nv = (uint8_t)(128 + ((int)vc - 128) * (int)kc / 256);
                    ur[cx] = bits ? rlut[nu] : nu;
                    vr[cx] = bits ? rlut[nv] : nv;
                }
            }
        };
        std::vector<uint8_t> mix(1088 * 720, 52);
        for (uint32_t r = 0; r < 480; r++)
            for (uint32_t c = 0; c < 1088; c++)
                if (r >= 100 && r < 220)
                    mix[r * 1088 + c] = (uint8_t)((40 + (c * 190) / 1088) & 0xff);
        for (uint32_t r = 0; r < 240; r++)
            for (uint32_t c = 0; c < 544; c++) {
                const bool green = (r >= 50 && r < 90 && c >= 100 && c < 200);
                mix[1088 * 480 + r * 1088 + c] = green ? 120 : (uint8_t)((c * 3 + r) & 0xff);
                mix[1088 * 480 + r * 1088 + 544 + c] = green ? 115 : (uint8_t)((255 - c * 2 + r) & 0xff);
            }
        const struct { uint32_t dw, dh; unsigned bits; bool key; const char *label; } cases[] = {
            {452, 200, 0, false, "SIMD bit-exact: 4-tap scale (452x200)"},
            {210, 96, 0, false, "SIMD bit-exact: 8-tap scale (210x96)"},
            {452, 200, 0, true, "SIMD bit-exact: 4-tap + key_background (bits=0)"},
            {452, 200, 2, true, "SIMD bit-exact: 4-tap + key_background (bits=2)"},
            {210, 96, 2, true, "SIMD bit-exact: 8-tap + key_background (bits=2)"},
        };
        for (const auto &tc : cases) {
            AtlasScaler sc;
            sc.configure(1088, 480, tc.dw, tc.dh, tc.bits);
            sc.set_black_background(tc.key);
            sc.scale(mix.data(), &out);
            std::vector<uint8_t> ref((size_t)tc.dw * crk::atlas_height(tc.dh));
            ref_plane(mix.data(), 1088, 1088, 480, ref.data(), tc.dw, tc.dw, tc.dh);
            ref_plane(mix.data() + 1088 * 480, 544, 1088, 240, ref.data() + tc.dw * tc.dh, tc.dw / 2, tc.dw, tc.dh / 2);
            ref_plane(mix.data() + 1088 * 480 + 544, 544, 1088, 240, ref.data() + tc.dw * tc.dh + tc.dw / 2, tc.dw / 2, tc.dw, tc.dh / 2);
            if (tc.key)
                ref_key(ref.data(), tc.dw, tc.dh, tc.bits);
            else if (tc.bits)
                crk::round_levels(ref.data(), ref.data(), ref.size(), tc.bits);
            ok(tc.label, out == ref);
        }
    }

    const struct { uint32_t w, h; } sizes[] = {{452, 200}, {560, 244}, {680, 300}, {800, 352}, {320, 140}};
    for (const auto &z : sizes) {
        AtlasScaler t;
        t.configure(1088, 480, z.w, z.h, 2);
        const auto t0 = std::chrono::steady_clock::now();
        for (int i = 0; i < 20; i++) t.scale(ramp.data(), &out);
        const double each = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count() / 20;
        std::printf("     1088x480 -> %ux%u: %.2f ms a frame on this machine, %zu B (%.1fx less than 783,360)\n", z.w, z.h,
                    each, t.dst_bytes(), 783360.0 / t.dst_bytes());
    }

    std::printf(failures ? "%d FAILED\n" : "all ok\n", failures);
    return failures ? 1 : 0;
}

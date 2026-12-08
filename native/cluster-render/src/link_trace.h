/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Robert Nisipeanu */
/* What the upload looked like second by second, for the log (README.md
 * "Upload budget"): the bytes the layers wrote, their budget holds, the
 * longest time from a frame's offer to its flush, the deepest TCP send
 * queue among the head unit's connections with the peer it goes to, the
 * heartbeats to the KOMBI and, for each layer that wrote, its frames,
 * whole and partial updates, rects and bytes. The last kSeconds stay in a
 * ring of fixed size. Next to it a second ring keeps the detail of the
 * last kDetailMs: every call made to RAMSES (setData, show, uniforms with
 * their values, texture binds, flushes with their bytes and time) and
 * every request a client sent, one short line each (note()), at most
 * kDetail lines. Both share one sequence, so a dump merges them in the
 * order they came. On an anomaly (a target lost, heartbeat replies
 * stopped, a refused or failed write or flush) they go to the log at once,
 * each line once at most: a dump writes only the lines no earlier dump
 * wrote. Once a minute, a summary.
 * Nothing here steers the cap: on the car none of these rose reliably
 * before a removal (README.md). */
#ifndef CRS_LINK_TRACE_H
#define CRS_LINK_TRACE_H

#include <stdarg.h>
#include <stdint.h>

#include <string>
#include <vector>

namespace crs {

/* The deepest send queue (tx_queue, bytes) among the established
 * connections of a /proc/net/tcp or tcp6 table, loopback left out, and its
 * peer ("a.b.c.d:port", or the table's hex for IPv6); -1 when none. */
int64_t deepest_send_queue(const std::string &table, std::string *peer);

struct VideoSecond;
/* A video's second in a few words: "in 20, exact 3 (12 rects, 40 KB),
 * packed 17 (17 rects, 90 KB), settle 1, refine 2, flips 4, setData 25 max
 * 64x64 130 KB"; counts of 0 after packed left out. */
std::string video_text(const VideoSecond &v);

/* What a video layer did in a second (video_layer.h): frames in (offered
 * or composed; repeats apart), stage()'s writes by kind (exact into the
 * atlas, packed 4x4 blocks), the settle, refine (the packed quad giving way
 * to the exact atlas), forced and uncover writes among them, budget holds,
 * the packed quad shown or hidden (flips), hidden tiles starting or
 * stopping (hides), and its setData calls: how many, the largest w x h,
 * their bytes and refusals. */
struct VideoSecond {
    uint32_t in = 0, repeats = 0;
    uint32_t exact = 0, exact_rects = 0, packed = 0, packed_rects = 0;
    uint64_t exact_bytes = 0, packed_bytes = 0;
    uint32_t settle = 0, refine = 0, forced = 0, uncover = 0, holds = 0, flips = 0, hides = 0;
    uint32_t set_data = 0, set_data_failed = 0, max_w = 0, max_h = 0;
    uint64_t set_data_bytes = 0;
};

/* A target's flushes in a second: how many, refused, the longest, and the
 * bytes the layers staged for them. */
struct FlushSecond {
    uint32_t flushes = 0, failed = 0;
    int64_t max_us = 0;
    uint64_t bytes = 0;
};

class LinkTrace {
public:
    static const int kSeconds = 60;
    /* Layers kept a second; more are counted, not kept. */
    static const int kLayers = 6;

    /* One layer's writes in a second (a target's composite: id 0). */
    struct LayerSecond {
        int target = -1;
        uint32_t id = 0;
        const char *kind = "";   /* a literal: Layer::kind() */
        uint32_t frames = 0, whole = 0, partial = 0, packed = 0, rects = 0, failed = 0;
        uint64_t bytes = 0;
        bool video = false;   /* v says more */
        VideoSecond v;
    };
    /* Targets whose flushes a second keeps. */
    static const int kTargets = 8;
    /* The detail ring: lines, their length at most, and how far back a
     * dump goes. */
    static const int kDetail = 3000;
    static const int kDetailChars = 96;
    static const int64_t kDetailMs = 10000;

    struct Second {
        int64_t end_ms = 0;       /* when it was sampled */
        uint64_t seq = 0;         /* set by add(), in the sequence note() shares */
        uint64_t kb = 0;          /* written */
        uint64_t holds = 0;       /* budget holds */
        int64_t flush_ms = -1;    /* offer to flush, the longest; -1: no frame */
        int64_t queue_kb = -1;    /* the deepest send queue; -1: not read */
        char peer[48] = {0};      /* its peer */
        /* Heartbeats sent and replies that second, and the time since the
         * last reply at its end (-1: none yet); hb_sent -1: not known. */
        int64_t hb_sent = -1, hb_replies = 0, hb_gap_ms = -1;
        int layers = 0;           /* in layer[] */
        int more = 0;             /* layers that wrote, not kept */
        LayerSecond layer[kLayers];
        FlushSecond flush[kTargets];   /* by target */

        void set_peer(const std::string &p);
        void add_layer(const LayerSecond &l);
    };

    /* The targets' names, by index, for the lines. */
    void set_targets(const std::vector<std::string> &names) { targets_ = names; }
    void add(const Second &s);
    /* The time note() stamps its lines with (the service's clock, set each
     * pass). */
    void set_now(int64_t now_ms) { now_ms_ = now_ms; }
    /* One line of detail, cut at kDetailChars. */
    void note(const char *fmt, ...) __attribute__((format(printf, 2, 3)));
    void vnote(const char *fmt, va_list ap);
    /* Detail lines kept. */
    size_t details() const { return d_count_; }
    /* The seconds kept, oldest first. */
    size_t size() const { return count_; }
    const Second &at(size_t i) const { return ring_[(head_ + kSeconds - count_ + i) % kSeconds]; }
    /* One second in one line, its end now_ms - end_ms before now_ms. */
    std::string line(const Second &s, int64_t now_ms) const;
    /* An anomaly at now_ms, into *lines: "anomaly: <why>; the history of
     * the last 60 s not yet written (N lines) follows", the seconds kept
     * and the detail lines of the last kDetailMs that no earlier dump
     * wrote, in the order they came, one for partial (the second under
     * way; nullptr: none), then "anomaly: end of history".
     * With no such second kept after an earlier dump, the one line "anomaly: <why> (its history
     * went out with the one before)". */
    void dump(const std::string &why, int64_t now_ms, const Second *partial, std::vector<std::string> *lines);
    /* The seconds since the last call, in one line; "" when nothing was
     * written. */
    std::string minute_text();

private:
    Second ring_[kSeconds];
    size_t head_ = 0, count_ = 0;   /* the next slot written; seconds kept */
    std::vector<std::string> targets_;
    uint64_t seq_ = 0, written_ = 0;   /* the last line added, second or detail; the last a dump wrote */
    struct Detail {
        int64_t ms = 0;
        uint64_t seq = 0;
        char text[kDetailChars];
    };
    Detail details_[kDetail];
    size_t d_head_ = 0, d_count_ = 0;
    int64_t now_ms_ = 0;
    const Detail &detail(size_t i) const { return details_[(d_head_ + kDetail - d_count_ + i) % kDetail]; }
    /* Since the last minute_text(). */
    uint64_t m_n_ = 0, m_kb_ = 0, m_top_ = 0, m_holds_ = 0;
    int64_t m_queue_ = -1, m_queue_sum_ = 0, m_queue_n_ = 0;
    std::string m_peer_;
};

/* A line of detail into the trace the service set (set_call_trace();
 * none: dropped), from the render thread only: the backends' calls to
 * RAMSES and the server's requests. */
void call_note(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
bool call_noting();
void set_call_trace(LinkTrace *t);
/* No trace from here on, if t is the one set. */
void unset_call_trace(LinkTrace *t);

}  // namespace crs

#endif

/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Robert Nisipeanu */
#include "link_trace.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace crs {

namespace {

bool is_ws(char c) { return c == ' ' || c == '\t' || c == '\r'; }

bool next_tok(const char *&p, const char *end, const char **tok, size_t *len)
{
    while (p < end && is_ws(*p))
        p++;
    if (p >= end)
        return false;
    *tok = p;
    while (p < end && !is_ws(*p))
        p++;
    *len = (size_t)(p - *tok);
    return true;
}

uint64_t parse_hex(const char *p, size_t len)
{
    uint64_t v = 0;
    for (size_t i = 0; i < len; i++) {
        const char c = p[i];
        unsigned d;
        if (c >= '0' && c <= '9')
            d = (unsigned)(c - '0');
        else if (c >= 'a' && c <= 'f')
            d = (unsigned)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F')
            d = (unsigned)(c - 'A' + 10);
        else
            break;
        v = (v << 4) | d;
    }
    return v;
}

/* "0100007F:1F90" (IPv4, little-endian hex) or 32 hex digits (IPv6). */
bool loopback(const char *addr, size_t len)
{
    const char *colon = static_cast<const char *>(std::memchr(addr, ':', len));
    const size_t hlen = colon ? (size_t)(colon - addr) : len;
    if (hlen == 8)
        return std::memcmp(addr + 6, "7F", 2) == 0;   /* 127.x.x.x */
    if (hlen == 32)
        return std::memcmp(addr, "00000000000000000000000001000000", 32) == 0 || /* ::1 */
               (std::memcmp(addr, "0000000000000000FFFF0000", 24) == 0 && std::memcmp(addr + 30, "7F", 2) == 0);
    return false;
}

std::string peer_text(const char *addr, size_t len)
{
    const char *colon = static_cast<const char *>(std::memchr(addr, ':', len));
    if (!colon || (size_t)(colon - addr) != 8)
        return std::string(addr, len);
    const unsigned long ip = (unsigned long)parse_hex(addr, 8);
    const unsigned long port = (unsigned long)parse_hex(colon + 1, len - 9);
    char b[32];
    std::snprintf(b, sizeof b, "%lu.%lu.%lu.%lu:%lu", ip & 0xff, (ip >> 8) & 0xff, (ip >> 16) & 0xff, ip >> 24, port);
    return b;
}

}  // namespace

std::string video_text(const VideoSecond &v)
{
    auto kb = [](uint64_t bytes) { return (unsigned long long)((bytes + 1023) / 1024); };
    char b[256];
    std::snprintf(b, sizeof b, "in %u, exact %u (%u rects, %llu KB), packed %u (%u rects, %llu KB)", v.in, v.exact,
                  v.exact_rects, kb(v.exact_bytes), v.packed, v.packed_rects, kb(v.packed_bytes));
    std::string s = b;
    const struct {
        const char *name;
        uint32_t n;
    } more[] = {{"repeats", v.repeats}, {"settle", v.settle}, {"refine", v.refine}, {"forced", v.forced},
                {"uncover", v.uncover}, {"holds", v.holds},     {"flips", v.flips},   {"hides", v.hides}};
    for (const auto &m : more)
        if (m.n)
            s += ", " + std::string(m.name) + " " + std::to_string((unsigned long)m.n);
    std::snprintf(b, sizeof b, ", setData %u max %ux%u %llu KB", v.set_data, v.max_w, v.max_h, kb(v.set_data_bytes));
    s += b;
    if (v.set_data_failed)
        s += " " + std::to_string((unsigned long)v.set_data_failed) + " refused";
    return s;
}

int64_t deepest_send_queue(const std::string &table, std::string *peer)
{
    const char *p = table.data(), *const end = p + table.size();
    const char *nl = static_cast<const char *>(std::memchr(p, '\n', (size_t)(end - p)));
    if (!nl)
        return -1;
    p = nl + 1;   /* past the header */
    int64_t best = -1;
    while (p < end) {
        nl = static_cast<const char *>(std::memchr(p, '\n', (size_t)(end - p)));
        const char *lend = nl ? nl : end;
        const char *cur = p;
        p = nl ? nl + 1 : end;
        const char *sl, *local, *remote, *st, *queues;
        size_t sl_n, local_n, remote_n, st_n, queues_n;
        if (!next_tok(cur, lend, &sl, &sl_n) || !next_tok(cur, lend, &local, &local_n) ||
            !next_tok(cur, lend, &remote, &remote_n) || !next_tok(cur, lend, &st, &st_n) ||
            !next_tok(cur, lend, &queues, &queues_n))
            continue;
        if (st_n != 2 || st[0] != '0' || st[1] != '1' || loopback(remote, remote_n))
            continue;
        const char *colon = static_cast<const char *>(std::memchr(queues, ':', queues_n));
        const size_t tx_n = colon ? (size_t)(colon - queues) : queues_n;
        const int64_t tx = (int64_t)parse_hex(queues, tx_n);
        if (tx > best) {
            best = tx;
            *peer = peer_text(remote, remote_n);
        }
    }
    return best;
}

void LinkTrace::Second::set_peer(const std::string &p)
{
    std::snprintf(peer, sizeof peer, "%s", p.c_str());
}

void LinkTrace::Second::add_layer(const LayerSecond &l)
{
    if (layers < kLayers)
        layer[layers++] = l;
    else
        more++;
}

void LinkTrace::add(const Second &s)
{
    ring_[head_] = s;
    ring_[head_].seq = ++seq_;
    head_ = (head_ + 1) % kSeconds;
    if (count_ < (size_t)kSeconds)
        count_++;
    m_n_++;
    m_kb_ += s.kb;
    m_top_ = s.kb > m_top_ ? s.kb : m_top_;
    m_holds_ += s.holds;
    if (s.queue_kb >= 0) {
        m_queue_sum_ += s.queue_kb;
        m_queue_n_++;
        if (s.queue_kb > m_queue_) {
            m_queue_ = s.queue_kb;
            m_peer_ = s.peer;
        }
    }
}

std::string LinkTrace::line(const Second &s, int64_t now_ms) const
{
    char b[256];
    const long long ago = (long long)(now_ms - s.end_ms);
    std::snprintf(b, sizeof b, "history -%lld.%lld s: %llu KB, %llu holds, flush ", ago / 1000, (ago % 1000) / 100,
                  (unsigned long long)s.kb, (unsigned long long)s.holds);
    std::string out = b;
    out += s.flush_ms < 0 ? std::string("-") : std::to_string((long long)s.flush_ms) + " ms";
    out += ", queue ";
    if (s.queue_kb < 0)
        out += "-";
    else
        out += std::to_string((long long)s.queue_kb) + " KB to " + s.peer;
    out += ", heartbeats ";
    if (s.hb_sent < 0) {
        out += "-";
    } else {
        std::snprintf(b, sizeof b, "%lld sent %lld replies, ", (long long)s.hb_sent, (long long)s.hb_replies);
        out += b;
        out += s.hb_gap_ms < 0 ? std::string("no reply yet") : std::to_string((long long)s.hb_gap_ms) + " ms since one";
    }
    for (int i = 0; i < s.layers; i++) {
        const LayerSecond &l = s.layer[i];
        const std::string target =
            l.target >= 0 && (size_t)l.target < targets_.size() ? targets_[l.target] : std::to_string(l.target);
        out += "; " + target + " " + l.kind;
        if (l.id)
            out += " " + std::to_string((unsigned long)l.id);
        if (l.video) {
            out += ": " + video_text(l.v);
            std::snprintf(b, sizeof b, ", %u frames %llu KB", l.frames, (unsigned long long)((l.bytes + 1023) / 1024));
            out += b;
        } else {
            std::snprintf(b, sizeof b, ": %u frames, %u whole, %u partial, %u rects, %llu KB", l.frames, l.whole,
                          l.partial, l.rects, (unsigned long long)((l.bytes + 1023) / 1024));
            out += b;
            if (l.packed)
                out += ", " + std::to_string((unsigned long)l.packed) + " packed";
        }
        if (l.failed)
            out += ", " + std::to_string((unsigned long)l.failed) + " failed";
    }
    if (s.more)
        out += "; " + std::to_string(s.more) + " more layers";
    for (int i = 0; i < kTargets; i++) {
        const FlushSecond &f = s.flush[i];
        if (!f.flushes)
            continue;
        const std::string target = (size_t)i < targets_.size() ? targets_[i] : std::to_string(i);
        std::snprintf(b, sizeof b, "; %s flush %u max %lld ms %llu KB each", target.c_str(), f.flushes,
                      (long long)((f.max_us + 999) / 1000), (unsigned long long)((f.bytes / f.flushes + 1023) / 1024));
        out += b;
        if (f.failed)
            out += ", " + std::to_string((unsigned long)f.failed) + " failed";
    }
    return out;
}

void LinkTrace::vnote(const char *fmt, va_list ap)
{
    Detail &d = details_[d_head_];
    d.ms = now_ms_;
    d.seq = ++seq_;
    std::vsnprintf(d.text, sizeof d.text, fmt, ap);
    d_head_ = (d_head_ + 1) % kDetail;
    if (d_count_ < (size_t)kDetail)
        d_count_++;
}

void LinkTrace::note(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vnote(fmt, ap);
    va_end(ap);
}

void LinkTrace::dump(const std::string &why, int64_t now_ms, const Second *partial, std::vector<std::string> *lines)
{
    size_t si = 0, di = 0;
    while (si < count_ && at(si).seq <= written_)
        si++;
    while (di < d_count_ && (detail(di).seq <= written_ || now_ms - detail(di).ms > kDetailMs))
        di++;
    if (si == count_ && di == d_count_ && written_) {
        lines->push_back("anomaly: " + why + " (its history went out with the one before)");
        return;
    }
    const size_t n = count_ - si + d_count_ - di + (partial ? 1 : 0);
    lines->push_back("anomaly: " + why + "; the history of the last 60 s not yet written (" + std::to_string(n) +
                     " lines) follows");
    char b[64];
    while (si < count_ || di < d_count_) {
        if (di == d_count_ || (si < count_ && at(si).seq < detail(di).seq)) {
            lines->push_back(line(at(si++), now_ms));
        } else {
            const Detail &d = detail(di++);
            const long long ago = (long long)(now_ms - d.ms);
            std::snprintf(b, sizeof b, "detail -%lld.%03lld s: ", ago / 1000, ago % 1000);
            lines->push_back(b + std::string(d.text));
        }
    }
    if (partial)
        lines->push_back(line(*partial, now_ms) + " (under way)");
    lines->push_back("anomaly: end of history");
    written_ = seq_;
}

namespace {
LinkTrace *call_trace = nullptr;
}

void set_call_trace(LinkTrace *t) { call_trace = t; }
bool call_noting() { return call_trace != nullptr; }

void unset_call_trace(LinkTrace *t)
{
    if (call_trace == t)
        call_trace = nullptr;
}

void call_note(const char *fmt, ...)
{
    if (!call_trace)
        return;
    va_list ap;
    va_start(ap, fmt);
    call_trace->vnote(fmt, ap);
    va_end(ap);
}

std::string LinkTrace::minute_text()
{
    const uint64_t n = m_n_, kb = m_kb_, top = m_top_, holds = m_holds_;
    const int64_t queue = m_queue_, queue_sum = m_queue_sum_, queue_n = m_queue_n_;
    const std::string peer = m_peer_;
    m_n_ = m_kb_ = m_top_ = m_holds_ = 0;
    m_queue_ = -1;
    m_queue_sum_ = m_queue_n_ = 0;
    m_peer_.clear();
    if (!kb)
        return "";
    char b[256];
    std::snprintf(b, sizeof b, "upload: in the last %llu s: %llu KB/s on average, %llu at most in a second, %llu budget "
                               "holds; send queue ",
                  (unsigned long long)n, (unsigned long long)(kb / n), (unsigned long long)top,
                  (unsigned long long)holds);
    std::string s = b;
    if (queue < 0)
        return s + "not read";
    std::snprintf(b, sizeof b, "%lld KB at most (to %s), %lld on average", (long long)queue, peer.c_str(),
                  (long long)(queue_sum / queue_n));
    return s + b;
}

}  // namespace crs

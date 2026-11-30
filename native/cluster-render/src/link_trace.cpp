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

void series(std::string *s, const char *name, const std::deque<LinkTrace::Second> &d,
            int64_t (*get)(const LinkTrace::Second &))
{
    *s += name;
    for (const LinkTrace::Second &x : d) {
        const int64_t v = get(x);
        *s += v < 0 ? std::string(" -") : " " + std::to_string((long long)v);
    }
}

}  // namespace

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

void LinkTrace::add(const Second &s)
{
    recent_.push_back(s);
    while (recent_.size() > (size_t)kSeconds)
        recent_.pop_front();
    minute_.push_back(s);
}

std::string LinkTrace::recent_text() const
{
    std::string s = "upload: the " + std::to_string(recent_.size()) + " s before, oldest first:";
    series(&s, " KB", recent_, [](const Second &x) { return (int64_t)x.kb; });
    series(&s, "; budget holds", recent_, [](const Second &x) { return (int64_t)x.holds; });
    series(&s, "; offer to flush ms", recent_, [](const Second &x) { return x.flush_ms; });
    series(&s, "; send queue KB", recent_, [](const Second &x) { return x.queue_kb; });
    const Second *deepest = nullptr;
    for (const Second &x : recent_)
        if (x.queue_kb >= 0 && (!deepest || x.queue_kb > deepest->queue_kb))
            deepest = &x;
    if (deepest)
        s += " (deepest to " + deepest->peer + ")";
    return s;
}

std::string LinkTrace::minute_text()
{
    uint64_t kb = 0, top = 0, holds = 0;
    int64_t queue = -1, queue_sum = 0, queue_n = 0;
    std::string peer;
    for (const Second &x : minute_) {
        kb += x.kb;
        top = x.kb > top ? x.kb : top;
        holds += x.holds;
        if (x.queue_kb >= 0) {
            queue_sum += x.queue_kb;
            queue_n++;
            if (x.queue_kb > queue) {
                queue = x.queue_kb;
                peer = x.peer;
            }
        }
    }
    const size_t n = minute_.size();
    minute_.clear();
    if (!kb)
        return "";
    char b[256];
    std::snprintf(b, sizeof b, "upload: in the last %zu s: %llu KB/s on average, %llu at most in a second, %llu budget "
                               "holds; send queue ",
                  n, (unsigned long long)(kb / n), (unsigned long long)top, (unsigned long long)holds);
    std::string s = b;
    if (queue < 0)
        return s + "not read";
    std::snprintf(b, sizeof b, "%lld KB at most (to %s), %lld on average", (long long)queue, peer.c_str(),
                  (long long)(queue_sum / queue_n));
    return s + b;
}

}  // namespace crs

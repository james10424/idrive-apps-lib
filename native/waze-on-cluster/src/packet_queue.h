// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Robert Nisipeanu
/* PacketQueue: datagrams from the receive threads (the AVB bridge's callback,
 * the UDP reader) to the decode thread, so a slow decode never holds up a
 * receive. A push copies the datagram into a recycled buffer from a small
 * bounded LIFO freelist (kMaxFree buffers of at most kKeepBytes each) and
 * returns; a pop hands the oldest one over and recycles the caller's old
 * buffer, keeping steady-state RSS small while avoiding allocations in steady
 * streaming. Buffers larger than kKeepBytes or beyond kMaxFree are freed.
 *
 * Bounded by a packet count and a byte total. A push that would exceed
 * either drops the oldest packets until it fits (a datagram larger than the
 * byte bound is dropped itself); the drops are counted, and the next packet
 * delivered carries how many were dropped right before it, so the decode
 * side can tell its own losses from the sender's.
 *
 * Each packet is stamped when it arrives, and a pop says how long it waited.
 * The pusher marks the first packet of each frame; a pop also says whether a
 * later frame's first packet was still waiting, so the decode side knows a
 * whole newer frame is queued behind the one it is finishing. Thread-safe. */
#ifndef WOC_PACKET_QUEUE_H
#define WOC_PACKET_QUEUE_H

#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

#include <chrono>
#include <mutex>
#include <vector>

namespace woc {

class PacketQueue {
public:
    struct Packet {
        std::vector<uint8_t> data;
        int source = 0;          /* the pusher's tag */
        uint32_t dropped = 0;    /* packets dropped by this queue right before this one */
        bool frame_start = false;   /* the pusher's mark: a frame's first packet */
        int64_t arrived_us = 0;  /* steady clock */
        int64_t waited_us = 0;   /* from its arrival until the pop */
        bool later_frame = false;   /* another frame start still waited when it was popped */
    };

    static const size_t kKeepBytes = 2048;
    static const size_t kMaxFree = 64;

    PacketQueue(size_t max_packets, size_t max_bytes) : slots_(max_packets), max_bytes_(max_bytes)
    {
        free_.reserve(kMaxFree);
    }

    static int64_t now_us()
    {
        return std::chrono::duration_cast<std::chrono::microseconds>(
                   std::chrono::steady_clock::now().time_since_epoch()).count();
    }

    void push(const uint8_t *data, size_t len, int source, bool frame_start = false)
    {
        const int64_t now = now_us();
        {
            std::lock_guard<std::mutex> lock(mutex_);
            while (count_ > 0 && (count_ == slots_.size() || bytes_ + len > max_bytes_))
                drop_oldest();
            if (len > max_bytes_ || slots_.empty()) {
                carry_++;
                overflows_++;
                return;
            }
            Packet &p = slots_[(head_ + count_) % slots_.size()];
            if (p.data.capacity() == 0 && !free_.empty()) {
                p.data = std::move(free_.back());
                free_.pop_back();
            }
            p.data.assign(data, data + len);
            p.source = source;
            p.dropped = carry_;
            p.frame_start = frame_start;
            p.arrived_us = now;
            carry_ = 0;
            count_++;
            bytes_ += len;
            starts_ += frame_start;
            if (count_ > high_)
                high_ = count_;
        }
        cv_.notify_one();
    }

    /* Non-blocking pop of the oldest packet; false when empty or closed. */
    bool try_pop(Packet *out)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (closed_ || count_ == 0)
            return false;
        take_front(out);
        return true;
    }

    /* The oldest packet into *out (its buffer goes back to the freelist),
     * waiting up to timeout_ms (negative: until a push, wake() or close());
     * false when there is none or the queue is closed. */
    bool pop(Packet *out, int timeout_ms)
    {
        std::unique_lock<std::mutex> lock(mutex_);
        auto ready = [this] { return count_ > 0 || closed_ || woken_; };
        if (timeout_ms < 0)
            cv_.wait(lock, ready);
        else
            cv_.wait_for_ms(lock, timeout_ms, ready);
        woken_ = false;
        if (closed_ || count_ == 0)
            return false;
        take_front(out);
        return true;
    }

    /* Ends the wait of a pop, or of the next one, at once: it returns the
     * oldest packet, or false when there is none. */
    void wake()
    {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            woken_ = true;
        }
        cv_.notify_all();
    }

    /* Wakes a pop; every later pop returns false. */
    void close()
    {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            closed_ = true;
        }
        cv_.notify_all();
    }

    bool closed() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return closed_;
    }
    uint64_t overflows() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return overflows_;
    }
    /* Bytes held in queued slots and the recycled buffer freelist. */
    size_t held_bytes() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        size_t n = 0;
        for (size_t i = 0; i < count_; i++)
            n += slots_[(head_ + i) % slots_.size()].data.capacity();
        for (const std::vector<uint8_t> &b : free_)
            n += b.capacity();
        return n;
    }
    /* How long the oldest packet waiting has waited; 0 for none. */
    int64_t oldest_wait_us() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return count_ ? now_us() - slots_[head_].arrived_us : 0;
    }
    /* The most packets waiting at once. */
    size_t high_water() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return high_;
    }

private:
    void recycle(std::vector<uint8_t> *buf)
    {
        buf->clear();
        if (buf->capacity() > 0 && buf->capacity() <= kKeepBytes && free_.size() < kMaxFree) {
            free_.push_back(std::move(*buf));
            std::vector<uint8_t>().swap(*buf);
        } else if (buf->capacity() > 0) {
            std::vector<uint8_t>().swap(*buf);
        }
    }

    void take_front(Packet *out)
    {
        Packet &p = slots_[head_];
        bytes_ -= p.data.size();
        starts_ -= p.frame_start;
        recycle(&out->data);
        out->data.swap(p.data);
        out->source = p.source;
        out->dropped = p.dropped;
        out->frame_start = p.frame_start;
        out->arrived_us = p.arrived_us;
        out->waited_us = now_us() - p.arrived_us;
        out->later_frame = starts_ > 0;
        head_ = (head_ + 1) % slots_.size();
        count_--;
    }

    void drop_oldest()
    {
        Packet &p = slots_[head_];
        bytes_ -= p.data.size();
        starts_ -= p.frame_start;
        recycle(&p.data);
        carry_ += p.dropped + 1;
        overflows_++;
        head_ = (head_ + 1) % slots_.size();
        count_--;
        if (count_ > 0) {
            slots_[head_].dropped += carry_;
            carry_ = 0;
        }
    }

    /* The iDrive 7 unit's libstdc++ creates std::condition_variable on
     * CLOCK_MONOTONIC, while the build toolchain's <condition_variable>
     * passes a CLOCK_REALTIME deadline to pthread_cond_timedwait. Configure a
     * pthread_cond_t directly on CLOCK_MONOTONIC (or relative waits on macOS,
     * which lacks pthread_condattr_setclock) so wait and clock agree. */
    class MonotonicCond {
    public:
        MonotonicCond()
        {
#ifdef __APPLE__
            pthread_cond_init(&cond_, nullptr);
#else
            pthread_condattr_t attr;
            pthread_condattr_init(&attr);
            pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
            pthread_cond_init(&cond_, &attr);
            pthread_condattr_destroy(&attr);
#endif
        }
        ~MonotonicCond() { pthread_cond_destroy(&cond_); }
        MonotonicCond(const MonotonicCond &) = delete;
        MonotonicCond &operator=(const MonotonicCond &) = delete;

        void notify_one() { pthread_cond_signal(&cond_); }
        void notify_all() { pthread_cond_broadcast(&cond_); }

        template <typename Pred>
        void wait(std::unique_lock<std::mutex> &lock, Pred pred)
        {
            pthread_mutex_t *m = lock.mutex()->native_handle();
            while (!pred())
                pthread_cond_wait(&cond_, m);
        }

        template <typename Pred>
        void wait_for_ms(std::unique_lock<std::mutex> &lock, int timeout_ms, Pred pred)
        {
            if (pred() || timeout_ms <= 0)
                return;
            pthread_mutex_t *m = lock.mutex()->native_handle();
#ifdef __APPLE__
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
            while (!pred()) {
                const auto rem = std::chrono::duration_cast<std::chrono::nanoseconds>(
                    deadline - std::chrono::steady_clock::now()).count();
                if (rem <= 0)
                    break;
                struct timespec rel;
                rel.tv_sec = (time_t)(rem / 1000000000LL);
                rel.tv_nsec = (long)(rem % 1000000000LL);
                if (pthread_cond_timedwait_relative_np(&cond_, m, &rel) != 0)
                    break;
            }
#else
            struct timespec ts;
            clock_gettime(CLOCK_MONOTONIC, &ts);
            ts.tv_sec += timeout_ms / 1000;
            ts.tv_nsec += (long)(timeout_ms % 1000) * 1000000L;
            if (ts.tv_nsec >= 1000000000L) {
                ts.tv_sec += 1;
                ts.tv_nsec -= 1000000000L;
            }
            while (!pred()) {
                if (pthread_cond_timedwait(&cond_, m, &ts) != 0)
                    break;
            }
#endif
        }

    private:
        pthread_cond_t cond_;
    };

    mutable std::mutex mutex_;
    MonotonicCond cv_;
    std::vector<Packet> slots_;
    std::vector<std::vector<uint8_t>> free_;
    const size_t max_bytes_;
    size_t head_ = 0, count_ = 0, bytes_ = 0, high_ = 0;
    size_t starts_ = 0;          /* frame starts waiting */
    uint32_t carry_ = 0;         /* drops not yet attributed to a packet still queued */
    uint64_t overflows_ = 0;
    bool closed_ = false;
    bool woken_ = false;
};

}  // namespace woc

#endif

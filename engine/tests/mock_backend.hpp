#pragma once

#include "p5hrt/engine/backend.hpp"

#include <cstdint>
#include <deque>
#include <vector>

namespace p5hrt::engine::test {

// Backend de simulación: cada lanzamiento termina un tiempo fijo después, en el
// primer poll cuyo `now` haya pasado ese instante. El test avanza el reloj y
// llama a poll; así el arbitraje multimodelo se valida de forma determinista sin
// dispositivo.
class MockBackend : public Backend {
public:
    MockBackend(uint32_t model_id, uint32_t capacity, uint64_t latency_ns)
        : model_id_(model_id), capacity_(capacity), latency_ns_(latency_ns)
    {
    }

    uint32_t model_id() const override { return model_id_; }
    uint32_t capacity() const override { return capacity_; }
    uint32_t in_flight() const override { return static_cast<uint32_t>(in_flight_.size()); }

    bool launch(uint64_t request_id, uint32_t /*token*/, uint64_t submit_ns) override
    {
        if (in_flight_.size() >= capacity_) {
            return false;
        }
        in_flight_.push_back({request_id, submit_ns + latency_ns_});
        ++launched_;
        return true;
    }

    size_t poll(Completion *out, size_t max) override
    {
        size_t n = 0;
        while (n < max && !in_flight_.empty() && in_flight_.front().complete_at <= now_) {
            out[n].request_id = in_flight_.front().request_id;
            out[n].status = fail_next_ > 0 ? (--fail_next_, -7) : 0;
            out[n].complete_ns = in_flight_.front().complete_at;
            in_flight_.pop_front();
            ++n;
        }
        return n;
    }

    // Control desde el test.
    void set_now(uint64_t now) { now_ = now; }
    void fail_next(uint32_t count) { fail_next_ = count; }
    uint64_t launched() const { return launched_; }

private:
    struct Job {
        uint64_t request_id;
        uint64_t complete_at;
    };

    uint32_t model_id_;
    uint32_t capacity_;
    uint64_t latency_ns_;
    uint64_t now_ = 0;
    uint32_t fail_next_ = 0;
    uint64_t launched_ = 0;
    std::deque<Job> in_flight_;
};

} // namespace p5hrt::engine::test

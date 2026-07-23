#include "p5hrt/trace.hpp"

namespace p5hrt {

TraceBuffer::TraceBuffer(size_t capacity) : records_(capacity == 0 ? 1 : capacity) {}

void TraceBuffer::record(const TraceRecord &record)
{
    records_[total_ % records_.size()] = record;
    ++total_;
}

size_t TraceBuffer::recent(TraceRecord *out, size_t max) const
{
    const size_t held = total_ < records_.size() ? static_cast<size_t>(total_) : records_.size();
    const size_t n = max < held ? max : held;
    for (size_t i = 0; i < n; ++i) {
        // total_-1 es la más reciente; se retrocede desde ahí.
        out[i] = records_[(total_ - 1 - i) % records_.size()];
    }
    return n;
}

bool TraceBuffer::find(uint64_t request_id, TraceRecord &out) const
{
    const size_t held = total_ < records_.size() ? static_cast<size_t>(total_) : records_.size();
    for (size_t i = 0; i < held; ++i) {
        const TraceRecord &candidate = records_[(total_ - 1 - i) % records_.size()];
        if (candidate.request_id == request_id) {
            out = candidate;
            return true;
        }
    }
    return false;
}

} // namespace p5hrt

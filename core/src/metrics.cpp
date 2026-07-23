#include "p5hrt/metrics.hpp"

namespace p5hrt {

MetricsTable::MetricsTable(size_t max_pairs) : max_pairs_(max_pairs == 0 ? 1 : max_pairs)
{
    entries_.reserve(max_pairs_);
}

MetricsEntry *MetricsTable::locate(uint32_t client_id, uint32_t model_id)
{
    for (MetricsEntry &entry : entries_) {
        if (entry.client_id == client_id && entry.model_id == model_id) {
            return &entry;
        }
    }
    if (entries_.size() >= max_pairs_) {
        return nullptr; // tabla llena: la combinación no se contabiliza aparte
    }
    MetricsEntry entry;
    entry.client_id = client_id;
    entry.model_id = model_id;
    entries_.push_back(entry);
    return &entries_.back();
}

void MetricsTable::on_submit(uint32_t client_id, uint32_t model_id)
{
    if (MetricsEntry *entry = locate(client_id, model_id)) {
        ++entry->submitted;
    }
}

void MetricsTable::on_reject(uint32_t client_id, uint32_t model_id)
{
    if (MetricsEntry *entry = locate(client_id, model_id)) {
        ++entry->rejected;
    }
}

void MetricsTable::on_complete(const TraceRecord &record)
{
    MetricsEntry *entry = locate(record.client_id, record.model_id);
    if (entry == nullptr) {
        return;
    }
    if (record.ok()) {
        ++entry->completed;
    } else {
        ++entry->failed;
    }
    entry->queue.add(record.queue_ns());
    entry->inference.add(record.inference_ns());
    entry->total.add(record.total_ns());
}

const MetricsEntry *MetricsTable::find(uint32_t client_id, uint32_t model_id) const
{
    for (const MetricsEntry &entry : entries_) {
        if (entry.client_id == client_id && entry.model_id == model_id) {
            return &entry;
        }
    }
    return nullptr;
}

size_t MetricsTable::snapshot(std::vector<MetricsEntry> &out) const
{
    out = entries_;
    return out.size();
}

MetricsEntry MetricsTable::aggregate() const
{
    MetricsEntry total;
    for (const MetricsEntry &entry : entries_) {
        total.submitted += entry.submitted;
        total.completed += entry.completed;
        total.failed += entry.failed;
        total.rejected += entry.rejected;
        total.queue.merge(entry.queue);
        total.inference.merge(entry.inference);
        total.total.merge(entry.total);
    }
    return total;
}

} // namespace p5hrt

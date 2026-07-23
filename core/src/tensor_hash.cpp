#include "p5hrt/tensor_hash.hpp"

#include <cstring>

namespace p5hrt {

namespace {

uint64_t next_random(uint64_t &state)
{
    state ^= state >> 12;
    state ^= state << 25;
    state ^= state >> 27;
    return state * 0x2545F4914F6CDD1DULL;
}

} // namespace

void fill_deterministic(uint8_t *data, size_t size, uint64_t seed)
{
    uint64_t state = seed != 0 ? seed : 0x9E3779B97F4A7C15ULL;
    size_t offset = 0;
    while (offset + sizeof(uint64_t) <= size) {
        const uint64_t value = next_random(state);
        std::memcpy(data + offset, &value, sizeof(value));
        offset += sizeof(value);
    }
    while (offset < size) {
        data[offset++] = static_cast<uint8_t>(next_random(state));
    }
}

uint64_t fnv1a(const uint8_t *data, size_t size, uint64_t hash)
{
    for (size_t offset = 0; offset < size; ++offset) {
        hash ^= data[offset];
        hash *= kFnvPrime;
    }
    return hash;
}

} // namespace p5hrt

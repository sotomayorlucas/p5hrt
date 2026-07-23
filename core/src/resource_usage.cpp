#include "p5hrt/resource_usage.hpp"

#include <malloc.h>
#include <sys/resource.h>

namespace p5hrt {

ResourceUsage sample_resource_usage()
{
    ResourceUsage usage;

    const struct mallinfo2 heap = ::mallinfo2();
    usage.heap_bytes = static_cast<int64_t>(heap.uordblks);

    rusage counters{};
    if (::getrusage(RUSAGE_SELF, &counters) == 0) {
        usage.max_rss_kb = counters.ru_maxrss;
        usage.minor_faults = counters.ru_minflt;
        usage.major_faults = counters.ru_majflt;
        usage.voluntary_switches = counters.ru_nvcsw;
        usage.involuntary_switches = counters.ru_nivcsw;
        usage.user_us = counters.ru_utime.tv_sec * 1000000 + counters.ru_utime.tv_usec;
        usage.system_us = counters.ru_stime.tv_sec * 1000000 + counters.ru_stime.tv_usec;
    }
    return usage;
}

ResourceUsage operator-(const ResourceUsage &after, const ResourceUsage &before)
{
    ResourceUsage difference;
    difference.heap_bytes = after.heap_bytes - before.heap_bytes;
    difference.max_rss_kb = after.max_rss_kb - before.max_rss_kb;
    difference.minor_faults = after.minor_faults - before.minor_faults;
    difference.major_faults = after.major_faults - before.major_faults;
    difference.voluntary_switches = after.voluntary_switches - before.voluntary_switches;
    difference.involuntary_switches = after.involuntary_switches - before.involuntary_switches;
    difference.user_us = after.user_us - before.user_us;
    difference.system_us = after.system_us - before.system_us;
    return difference;
}

} // namespace p5hrt

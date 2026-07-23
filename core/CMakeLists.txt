add_library(p5hrt_core STATIC
    src/json.cpp
    src/sysread.cpp
    src/hostinfo.cpp
    src/stats.cpp
    src/page_buffer.cpp
    src/resource_usage.cpp
    src/cpu_sampler.cpp
    src/tensor_hash.cpp
    src/histogram.cpp
    src/trace.cpp
    src/metrics.cpp)

target_include_directories(p5hrt_core PUBLIC include)
target_link_libraries(p5hrt_core PUBLIC Threads::Threads)

add_library(p5hrt::core ALIAS p5hrt_core)

if(P5HRT_BUILD_TESTS)
    add_subdirectory(tests)
endif()

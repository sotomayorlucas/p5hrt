add_library(p5hrt_stream STATIC
    src/sample_history.cpp
    src/window.cpp
    src/telemetry.cpp)

target_include_directories(p5hrt_stream PUBLIC include)
target_link_libraries(p5hrt_stream PUBLIC p5hrt::core)

add_library(p5hrt::stream ALIAS p5hrt_stream)

if(P5HRT_BUILD_TESTS)
    add_subdirectory(tests)
endif()

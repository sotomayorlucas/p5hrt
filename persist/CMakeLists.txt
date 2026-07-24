add_library(p5hrt_persist STATIC
    src/event_log.cpp
    src/dataset.cpp)

target_include_directories(p5hrt_persist PUBLIC include)
target_link_libraries(p5hrt_persist PUBLIC p5hrt::core)

add_library(p5hrt::persist ALIAS p5hrt_persist)

if(P5HRT_BUILD_TESTS)
    add_subdirectory(tests)
endif()

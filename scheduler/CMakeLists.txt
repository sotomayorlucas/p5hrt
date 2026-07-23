add_library(p5hrt_scheduler STATIC
    src/scheduler.cpp)

target_include_directories(p5hrt_scheduler PUBLIC include)
target_link_libraries(p5hrt_scheduler PUBLIC p5hrt::core)

add_library(p5hrt::scheduler ALIAS p5hrt_scheduler)

if(P5HRT_BUILD_TESTS)
    add_subdirectory(tests)
endif()

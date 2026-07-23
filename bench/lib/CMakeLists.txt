add_library(p5hrt_bench STATIC
    src/context.cpp
    src/preprocessor.cpp
    src/runner.cpp)

target_include_directories(p5hrt_bench PUBLIC include)
target_link_libraries(p5hrt_bench PUBLIC p5hrt::core p5hrt::hailo)

add_library(p5hrt::bench ALIAS p5hrt_bench)

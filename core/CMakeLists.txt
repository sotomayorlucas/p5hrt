add_library(p5hrt_core STATIC
    src/json.cpp
    src/sysread.cpp
    src/hostinfo.cpp)

target_include_directories(p5hrt_core PUBLIC include)
target_link_libraries(p5hrt_core PUBLIC Threads::Threads)

add_library(p5hrt::core ALIAS p5hrt_core)

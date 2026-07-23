add_library(p5hrt_ipc STATIC
    src/layout.cpp
    src/session_view.cpp
    src/shared_segment.cpp
    src/notifier.cpp
    src/protocol.cpp)

target_include_directories(p5hrt_ipc PUBLIC include)
target_link_libraries(p5hrt_ipc PUBLIC p5hrt::core)

add_library(p5hrt::ipc ALIAS p5hrt_ipc)

if(P5HRT_BUILD_TESTS)
    add_subdirectory(tests)
endif()

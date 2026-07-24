add_library(p5hrt_engine STATIC
    src/engine.cpp)

target_include_directories(p5hrt_engine PUBLIC include)
target_link_libraries(p5hrt_engine PUBLIC p5hrt::core p5hrt::scheduler)

add_library(p5hrt::engine ALIAS p5hrt_engine)

if(P5HRT_BUILD_TESTS)
    add_subdirectory(tests)
endif()

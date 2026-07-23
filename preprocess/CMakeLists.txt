add_library(p5hrt_preprocess STATIC
    src/kernels_scalar.cpp
    src/window_quantizer.cpp)

target_include_directories(p5hrt_preprocess PUBLIC include)
target_link_libraries(p5hrt_preprocess PUBLIC p5hrt::core)

add_library(p5hrt::preprocess ALIAS p5hrt_preprocess)

if(P5HRT_BUILD_TESTS)
    add_subdirectory(tests)
endif()

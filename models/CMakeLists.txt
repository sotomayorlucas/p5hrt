add_library(p5hrt_models STATIC
    src/manifest.cpp)

target_include_directories(p5hrt_models PUBLIC include)
target_link_libraries(p5hrt_models PUBLIC p5hrt::core)

add_library(p5hrt::models ALIAS p5hrt_models)

if(P5HRT_BUILD_TESTS)
    add_subdirectory(tests)
endif()

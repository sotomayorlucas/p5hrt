add_executable(p5hrt-direct
    main.cpp
    harness.cpp
    render.cpp)

target_link_libraries(p5hrt-direct PRIVATE p5hrt::core p5hrt::hailo p5hrt::bench)

target_compile_definitions(p5hrt-direct PRIVATE
    P5HRT_VERSION="${PROJECT_VERSION}"
    P5HRT_GIT_COMMIT="${P5HRT_GIT_COMMIT}"
    P5HRT_BUILD_TYPE="${CMAKE_BUILD_TYPE}"
    P5HRT_HAILORT_BUILD_VERSION="${HailoRT_VERSION}")

install(TARGETS p5hrt-direct RUNTIME DESTINATION bin)

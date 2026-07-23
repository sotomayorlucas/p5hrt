add_executable(p5hrt-bench
    main.cpp
    suite.cpp
    render.cpp)

target_link_libraries(p5hrt-bench PRIVATE p5hrt::core p5hrt::hailo p5hrt::bench)

target_compile_definitions(p5hrt-bench PRIVATE
    P5HRT_VERSION="${PROJECT_VERSION}"
    P5HRT_GIT_COMMIT="${P5HRT_GIT_COMMIT}"
    P5HRT_BUILD_TYPE="${CMAKE_BUILD_TYPE}"
    P5HRT_HAILORT_BUILD_VERSION="${HailoRT_VERSION}")

install(TARGETS p5hrt-bench RUNTIME DESTINATION bin)

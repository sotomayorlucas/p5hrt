add_executable(p5hrt-probe
    main.cpp
    collect.cpp
    render_text.cpp
    render_json.cpp)

target_link_libraries(p5hrt-probe PRIVATE p5hrt::core p5hrt::hailo)

target_compile_definitions(p5hrt-probe PRIVATE
    P5HRT_VERSION="${PROJECT_VERSION}"
    P5HRT_GIT_COMMIT="${P5HRT_GIT_COMMIT}"
    P5HRT_BUILD_TYPE="${CMAKE_BUILD_TYPE}"
    P5HRT_HAILORT_BUILD_VERSION="${HailoRT_VERSION}")

install(TARGETS p5hrt-probe RUNTIME DESTINATION bin)

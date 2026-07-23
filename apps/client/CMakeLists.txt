add_library(p5hrt_client STATIC
    src/client.cpp)

target_include_directories(p5hrt_client PUBLIC include)
target_link_libraries(p5hrt_client PUBLIC p5hrt::core p5hrt::ipc)

add_library(p5hrt::client ALIAS p5hrt_client)

# p5hrtctl: inspeccion del daemon.
add_executable(p5hrtctl tools/p5hrtctl.cpp)
target_link_libraries(p5hrtctl PRIVATE p5hrt::client p5hrt::core)
install(TARGETS p5hrtctl RUNTIME DESTINATION bin)

# p5hrt-bench-client: rendimiento a traves del daemon, para comparar contra
# p5hrt-direct. Enlaza con hailo para poder cargar el mismo HEF en local y
# comprobar que la huella coincide byte a byte.
add_executable(p5hrt-bench-client tools/bench_client.cpp)
target_link_libraries(p5hrt-bench-client PRIVATE p5hrt::client p5hrt::core p5hrt::hailo)
target_compile_definitions(p5hrt-bench-client PRIVATE
    P5HRT_VERSION="${PROJECT_VERSION}"
    P5HRT_GIT_COMMIT="${P5HRT_GIT_COMMIT}")
install(TARGETS p5hrt-bench-client RUNTIME DESTINATION bin)

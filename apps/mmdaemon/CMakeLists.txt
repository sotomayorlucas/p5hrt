add_executable(p5hrtd-mm main.cpp mm_server.cpp)
target_link_libraries(p5hrtd-mm PRIVATE
    p5hrt::core p5hrt::ipc p5hrt::hailo p5hrt::engine p5hrt::models Threads::Threads)
install(TARGETS p5hrtd-mm RUNTIME DESTINATION bin)

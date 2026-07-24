add_executable(fft-probe main.cpp)
target_link_libraries(fft-probe PRIVATE
    p5hrt::hailo p5hrt::stream p5hrt::core Threads::Threads)
install(TARGETS fft-probe RUNTIME DESTINATION bin)

add_executable(classify-probe main.cpp)
target_link_libraries(classify-probe PRIVATE
    p5hrt::hailo p5hrt::persist p5hrt::core Threads::Threads)
install(TARGETS classify-probe RUNTIME DESTINATION bin)

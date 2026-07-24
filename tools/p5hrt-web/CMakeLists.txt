add_executable(p5hrt-web main.cpp)
target_link_libraries(p5hrt-web PRIVATE
    p5hrt::client p5hrt::persist p5hrt::core Threads::Threads)
install(TARGETS p5hrt-web RUNTIME DESTINATION bin)

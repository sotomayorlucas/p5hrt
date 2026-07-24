add_executable(p5hrt-top main.cpp)
target_link_libraries(p5hrt-top PRIVATE
    p5hrt::client p5hrt::persist p5hrt::core Threads::Threads)
install(TARGETS p5hrt-top RUNTIME DESTINATION bin)

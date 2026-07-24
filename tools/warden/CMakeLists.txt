add_executable(p5hrt-warden main.cpp)
target_link_libraries(p5hrt-warden PRIVATE p5hrt::core Threads::Threads)
install(TARGETS p5hrt-warden RUNTIME DESTINATION bin)

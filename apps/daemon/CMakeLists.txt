add_executable(p5hrtd
    main.cpp
    server.cpp
    session.cpp)

target_link_libraries(p5hrtd PRIVATE p5hrt::core p5hrt::ipc p5hrt::hailo Threads::Threads)

install(TARGETS p5hrtd RUNTIME DESTINATION bin)

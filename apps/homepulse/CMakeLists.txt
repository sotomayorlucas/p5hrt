add_executable(homepulse main.cpp)
target_link_libraries(homepulse PRIVATE
    p5hrt::client p5hrt::stream p5hrt::preprocess p5hrt::persist p5hrt::core Threads::Threads)
install(TARGETS homepulse RUNTIME DESTINATION bin)

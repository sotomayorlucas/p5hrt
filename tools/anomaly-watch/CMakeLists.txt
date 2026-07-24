add_executable(anomaly-watch main.cpp)
target_link_libraries(anomaly-watch PRIVATE
    p5hrt::client p5hrt::stream p5hrt::core Threads::Threads)
install(TARGETS anomaly-watch RUNTIME DESTINATION bin)

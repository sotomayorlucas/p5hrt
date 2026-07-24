add_executable(cron-watch main.cpp)
target_link_libraries(cron-watch PRIVATE
    p5hrt::client p5hrt::stream p5hrt::core Threads::Threads)
install(TARGETS cron-watch RUNTIME DESTINATION bin)

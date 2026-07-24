add_executable(p5hrt-event-log-tests test_event_log.cpp)
target_link_libraries(p5hrt-event-log-tests PRIVATE p5hrt::persist p5hrt::core Threads::Threads)

add_test(NAME event_log COMMAND p5hrt-event-log-tests)
set_tests_properties(event_log PROPERTIES TIMEOUT 120)

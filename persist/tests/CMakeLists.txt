add_executable(p5hrt-event-log-tests test_event_log.cpp)
target_link_libraries(p5hrt-event-log-tests PRIVATE p5hrt::persist p5hrt::core Threads::Threads)

add_test(NAME event_log COMMAND p5hrt-event-log-tests)
set_tests_properties(event_log PROPERTIES TIMEOUT 120)

add_executable(p5hrt-dataset-tests test_dataset.cpp)
target_link_libraries(p5hrt-dataset-tests PRIVATE p5hrt::persist p5hrt::core)

add_test(NAME dataset COMMAND p5hrt-dataset-tests)
set_tests_properties(dataset PROPERTIES TIMEOUT 120)

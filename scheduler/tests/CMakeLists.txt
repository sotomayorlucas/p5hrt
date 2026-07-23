add_executable(p5hrt-scheduler-tests test_scheduler.cpp)
target_link_libraries(p5hrt-scheduler-tests PRIVATE p5hrt::scheduler p5hrt::core)
add_test(NAME scheduler COMMAND p5hrt-scheduler-tests)
set_tests_properties(scheduler PROPERTIES TIMEOUT 60)

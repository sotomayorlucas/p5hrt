add_executable(p5hrt-observ-tests test_observ.cpp)
target_link_libraries(p5hrt-observ-tests PRIVATE p5hrt::core)
add_test(NAME observ COMMAND p5hrt-observ-tests)
set_tests_properties(observ PROPERTIES TIMEOUT 60)

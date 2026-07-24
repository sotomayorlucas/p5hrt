add_executable(p5hrt-engine-tests test_engine.cpp)
target_link_libraries(p5hrt-engine-tests PRIVATE p5hrt::engine p5hrt::core)
add_test(NAME engine COMMAND p5hrt-engine-tests)
set_tests_properties(engine PROPERTIES TIMEOUT 60)

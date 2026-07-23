add_executable(p5hrt-stream-tests test_stream.cpp)
target_link_libraries(p5hrt-stream-tests PRIVATE p5hrt::stream p5hrt::core)

add_test(NAME stream COMMAND p5hrt-stream-tests)
set_tests_properties(stream PROPERTIES TIMEOUT 120)

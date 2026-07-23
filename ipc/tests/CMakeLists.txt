add_executable(p5hrt-ipc-tests test_ipc.cpp)
target_link_libraries(p5hrt-ipc-tests PRIVATE p5hrt::ipc p5hrt::core)

add_test(NAME ipc COMMAND p5hrt-ipc-tests)
set_tests_properties(ipc PROPERTIES TIMEOUT 120)

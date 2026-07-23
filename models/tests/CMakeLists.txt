add_executable(p5hrt-manifest-tests test_manifest.cpp)
target_link_libraries(p5hrt-manifest-tests PRIVATE p5hrt::models p5hrt::core)
add_test(NAME manifest COMMAND p5hrt-manifest-tests)
set_tests_properties(manifest PROPERTIES TIMEOUT 60)

add_executable(p5hrt-preprocess-tests test_preprocess.cpp)
# Enlaza con HailoRT solo para validar la cuantización contra su implementación.
target_link_libraries(p5hrt-preprocess-tests
    PRIVATE p5hrt::preprocess p5hrt::core HailoRT::libhailort)

add_test(NAME preprocess COMMAND p5hrt-preprocess-tests)
set_tests_properties(preprocess PROPERTIES TIMEOUT 120)

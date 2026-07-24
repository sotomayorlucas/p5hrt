# Prueba on-device: se ejecuta desde la raiz del repo para hallar el HEF.
add_executable(p5hrt-hailo-backend-tests test_hailo_backend.cpp)
target_link_libraries(p5hrt-hailo-backend-tests PRIVATE p5hrt::hailo p5hrt::engine p5hrt::core)
add_test(NAME hailo_backend COMMAND p5hrt-hailo-backend-tests)
set_tests_properties(hailo_backend PROPERTIES TIMEOUT 120 WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")

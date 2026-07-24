add_library(p5hrt_hailo STATIC
    src/hailo_info.cpp
    src/hef_session.cpp
    src/hailo_backend.cpp)

target_include_directories(p5hrt_hailo PUBLIC include)
# hef_session.hpp expone tipos de HailoRT, asi que la dependencia es publica:
# quien mide necesita hablar con ConfiguredInferModel sin capas intermedias.
# hailo_backend implementa la interfaz del despachador, de ahi p5hrt::engine.
target_link_libraries(p5hrt_hailo PUBLIC p5hrt::core p5hrt::engine HailoRT::libhailort)

add_library(p5hrt::hailo ALIAS p5hrt_hailo)

if(P5HRT_BUILD_TESTS)
    add_subdirectory(tests)
endif()

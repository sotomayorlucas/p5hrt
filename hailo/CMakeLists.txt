add_library(p5hrt_hailo STATIC
    src/hailo_info.cpp
    src/hef_session.cpp)

target_include_directories(p5hrt_hailo PUBLIC include)
# hef_session.hpp expone tipos de HailoRT, asi que la dependencia es publica:
# quien mide necesita hablar con ConfiguredInferModel sin capas intermedias.
target_link_libraries(p5hrt_hailo PUBLIC p5hrt::core HailoRT::libhailort)

add_library(p5hrt::hailo ALIAS p5hrt_hailo)

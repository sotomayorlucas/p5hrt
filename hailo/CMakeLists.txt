add_library(p5hrt_hailo STATIC
    src/hailo_info.cpp)

target_include_directories(p5hrt_hailo PUBLIC include)
target_link_libraries(p5hrt_hailo
    PUBLIC p5hrt::core
    PRIVATE HailoRT::libhailort)

add_library(p5hrt::hailo ALIAS p5hrt_hailo)

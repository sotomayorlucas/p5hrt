cmake_minimum_required(VERSION 3.22)

project(p5hrt
    VERSION 0.1.0
    DESCRIPTION "Runtime de inferencia local para Raspberry Pi 5 + Hailo-8L"
    LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "" FORCE)
endif()

# La plataforma esta congelada: Raspberry Pi 5, Cortex-A76, ARM64.
# No se persigue portabilidad; se persigue codigo que el compilador
# pueda especializar para este nucleo.
if(CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|arm64")
    add_compile_options(-mcpu=cortex-a76)
else()
    message(WARNING "p5hrt esta pensado para aarch64/Cortex-A76; compilando sin -mcpu")
endif()

add_compile_options(-Wall -Wextra -Wpedantic -Wconversion -Wshadow)

option(P5HRT_WERROR "Tratar los avisos como errores" OFF)
option(P5HRT_BUILD_TESTS "Compilar las pruebas" ON)
if(P5HRT_WERROR)
    add_compile_options(-Werror)
endif()

# Un anillo sin cerrojos escrito a mano no se valida ejecutandolo y viendo que
# no falla: se valida con un sanitizer que entienda el modelo de memoria.
set(P5HRT_SANITIZE "" CACHE STRING "Sanitizer: thread, address o undefined")
if(P5HRT_SANITIZE)
    add_compile_options(-fsanitize=${P5HRT_SANITIZE} -fno-omit-frame-pointer -g)
    add_link_options(-fsanitize=${P5HRT_SANITIZE})
    message(STATUS "  sanitizer  : ${P5HRT_SANITIZE}")
endif()

# LTO en builds de release (Beta 2): medido +1% fps, -3 us en p50 y ~28% menos
# binario, sin cambios de codigo ni riesgo. Se desactiva con sanitizers (LTO los
# ralentiza y ensucia sus informes) y en Debug.
if(NOT P5HRT_SANITIZE AND
   (CMAKE_BUILD_TYPE STREQUAL "Release" OR CMAKE_BUILD_TYPE STREQUAL "RelWithDebInfo"))
    include(CheckIPOSupported)
    check_ipo_supported(RESULT P5HRT_IPO_OK OUTPUT P5HRT_IPO_MSG)
    if(P5HRT_IPO_OK)
        set(CMAKE_INTERPROCEDURAL_OPTIMIZATION ON)
        message(STATUS "  LTO        : ON")
    else()
        message(STATUS "  LTO        : no soportado (${P5HRT_IPO_MSG})")
    endif()
endif()

# --- Metadatos de compilacion, inyectados en p5hrt-probe -------------------
find_package(Git QUIET)
set(P5HRT_GIT_COMMIT "unknown")
if(GIT_FOUND AND EXISTS "${CMAKE_SOURCE_DIR}/.git")
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" describe --always --dirty --tags
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        OUTPUT_VARIABLE P5HRT_GIT_COMMIT
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET)
endif()

# El HailoRTConfigVersion.cmake que distribuye Hailo solo acepta una
# coincidencia exacta de version, asi que la version esperada es un parametro
# explicito: si la Pi cambia de HailoRT queremos enterarnos al configurar, no
# a mitad de una tanda de benchmarks.
set(P5HRT_HAILORT_VERSION "4.23.0" CACHE STRING "Version de HailoRT contra la que se compila")
find_package(HailoRT ${P5HRT_HAILORT_VERSION} REQUIRED)
find_package(Threads REQUIRED)

if(P5HRT_BUILD_TESTS)
    enable_testing()
endif()

add_subdirectory(core)
add_subdirectory(ipc)
add_subdirectory(stream)
add_subdirectory(persist)
add_subdirectory(preprocess)
add_subdirectory(scheduler)
add_subdirectory(models)
add_subdirectory(engine)
add_subdirectory(hailo)
add_subdirectory(tools)
add_subdirectory(bench)
add_subdirectory(apps/daemon)
add_subdirectory(apps/client)
add_subdirectory(apps/homepulse)

message(STATUS "p5hrt ${PROJECT_VERSION} (${P5HRT_GIT_COMMIT})")
message(STATUS "  build type : ${CMAKE_BUILD_TYPE}")
message(STATUS "  HailoRT    : ${HailoRT_VERSION}")

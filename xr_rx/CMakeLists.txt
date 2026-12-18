# SPDX-License-Identifier: GPL-2.0-only
cmake_minimum_required(VERSION 3.22)
project(skytune_xr LANGUAGES C CXX)
if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
    message(FATAL_ERROR "The XR shared memory receiver needs Linux")
endif()
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(SKY_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/..")
set(KP "${SKY_ROOT}/kepyur/native")
# Link only the decoder libraries. The pinned tree also contains independent
# radio, Android and headset targets with platform-specific requirements.
if(NOT EXISTS "${KP}/dsp/sources.cmake")
    message(FATAL_ERROR "Run git submodule update --init kepyur at the repository root")
endif()
include("${KP}/dsp/sources.cmake")
add_library(kepyur_dsp STATIC ${KEPYUR_DSP_SOURCES})
target_include_directories(kepyur_dsp PUBLIC "${KP}/dsp")
set(HDZ "${KP}/dsp/hdz")
add_library(hdz_dsp STATIC
    ${HDZ}/tables.cpp ${HDZ}/blocks.cpp ${HDZ}/resample.cpp ${HDZ}/fft.cpp
    ${HDZ}/frontend.cpp ${HDZ}/datalink.cpp ${HDZ}/hdz.cpp ${HDZ}/select.cpp)
target_include_directories(hdz_dsp PUBLIC "${HDZ}")
foreach(target kepyur_dsp hdz_dsp)
    target_compile_options(${target} PRIVATE -O3 -ffast-math -Wall -Wextra)
endforeach()
add_executable(hdz_replay "${KP}/tools/hdz_replay.cpp")
target_link_libraries(hdz_replay PRIVATE hdz_dsp)
find_package(Threads REQUIRED)
find_package(Python3 3.10 COMPONENTS Interpreter REQUIRED)
find_path(FFTW_HEADER fftw3.h REQUIRED)
find_library(FFTW_FLOAT fftw3f REQUIRED)

set(STREAM host/stream)
add_executable(w1700k-stream
    ${STREAM}/src/flatten.cpp ${STREAM}/src/ingest.cpp
    ${STREAM}/src/main.cpp ${STREAM}/src/publish.cpp)
target_include_directories(w1700k-stream PRIVATE ${STREAM}/include "${FFTW_HEADER}")
target_link_libraries(w1700k-stream PRIVATE "${FFTW_FLOAT}" Threads::Threads rt)

add_library(xr_source STATIC "${SKY_ROOT}/backends/xr1710g/shm.cpp")
target_include_directories(xr_source PUBLIC "${SKY_ROOT}" ${STREAM}/include)
target_link_libraries(xr_source PUBLIC Threads::Threads rt)
add_executable(skytune-xr main.cpp)
target_link_libraries(skytune-xr PRIVATE xr_source hdz_dsp kepyur_dsp atomic)
add_executable(xr-source-test tests/source_test.cpp)
target_link_libraries(xr-source-test PRIVATE xr_source)
foreach(target w1700k-stream xr_source skytune-xr xr-source-test)
    target_compile_options(${target} PRIVATE -Wall -Wextra -Werror)
endforeach()

add_executable(xr-fixtures "${SKY_ROOT}/win_rx/fixtures/make_fixtures.cpp")
target_include_directories(xr-fixtures PRIVATE "${KP}/tools")
target_link_libraries(xr-fixtures PRIVATE hdz_dsp kepyur_dsp atomic)

enable_testing()
add_test(NAME source COMMAND xr-source-test)
foreach(check startup_test test_published)
    add_test(NAME ${check} COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/${check}.py" $<TARGET_FILE:w1700k-stream>)
endforeach()
add_test(NAME stream COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_stream.py" -v)
set_tests_properties(stream PROPERTIES ENVIRONMENT "XR_STREAM=$<TARGET_FILE:w1700k-stream>")
set_tests_properties(source startup_test test_published stream PROPERTIES TIMEOUT 60)

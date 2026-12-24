# anyplay-ndi-fake always builds and never needs the NDI SDK.
# anyplay-ndi, the real helper, builds only when NDI_SDK_DIR names an SDK folder.
cmake_minimum_required(VERSION 3.20)
# The oldest macOS that AnyPlay supports.
set(CMAKE_OSX_DEPLOYMENT_TARGET "13.0" CACHE STRING "")
project(anyplay-ndi VERSION 1.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release)
endif()
# A static C runtime, so the helper is one file that needs no redistributable.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

option(SANITIZE "Build with the address and undefined behaviour sanitizers" OFF)
set(NDI_SDK_DIR "$ENV{NDI_SDK_DIR}" CACHE PATH "Folder of the NDI SDK. Empty: fake runtime only")

find_package(Threads REQUIRED)

add_library(core STATIC
  src/helper.cpp src/json.cpp src/output.cpp src/ring.cpp src/session.cpp)
if(WIN32)
  target_sources(core PRIVATE src/shm_windows.cpp)
else()
  target_sources(core PRIVATE src/shm_posix.cpp)
endif()
target_include_directories(core PUBLIC src)
target_link_libraries(core PUBLIC Threads::Threads)
target_compile_definitions(core PRIVATE HELPER_VERSION="${PROJECT_VERSION}")
if(MSVC)
  target_compile_options(core PUBLIC /W4 /WX /utf-8 /permissive-)
  target_compile_definitions(core PUBLIC NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
else()
  target_compile_options(core PUBLIC -Wall -Wextra -Werror)
  if(SANITIZE)
    target_compile_options(core PUBLIC -fsanitize=address,undefined -fno-sanitize-recover=all)
    target_link_options(core PUBLIC -fsanitize=address,undefined)
  endif()
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_libraries(core PUBLIC rt)
  endif()
endif()

add_executable(anyplay-ndi-fake src/main.cpp src/runtime_fake.cpp)
target_link_libraries(anyplay-ndi-fake PRIVATE core)

if(NDI_SDK_DIR)
  if(WIN32)
    set(SDK_INCLUDE "${NDI_SDK_DIR}/Include")
  elseif(APPLE)
    set(SDK_INCLUDE "${NDI_SDK_DIR}/include")
  else()
    message(FATAL_ERROR "The NDI helper is for macOS and Windows only.")
  endif()
  if(NOT IS_DIRECTORY "${SDK_INCLUDE}")
    message(FATAL_ERROR "NDI_SDK_DIR has no include folder: ${SDK_INCLUDE}")
  endif()
  add_executable(anyplay-ndi src/main.cpp src/runtime_ndi.cpp)
  target_include_directories(anyplay-ndi SYSTEM PRIVATE "${SDK_INCLUDE}")
  target_link_libraries(anyplay-ndi PRIVATE core)
endif()

include(CTest)
if(BUILD_TESTING)
  find_package(Python3 REQUIRED COMPONENTS Interpreter)
  add_executable(unit tests/unit.cpp)
  target_link_libraries(unit PRIVATE core)
  add_test(NAME unit COMMAND unit)
  # The protocol tests mostly wait, so four parts run side by side.
  foreach(part RANGE 3)
    add_test(NAME protocol_${part}
      COMMAND Python3::Interpreter -B "${PROJECT_SOURCE_DIR}/tests/test_protocol.py" -v)
    set_tests_properties(protocol_${part} PROPERTIES
      ENVIRONMENT "HELPER=$<TARGET_FILE:anyplay-ndi-fake>;SHARD=${part}/4" TIMEOUT 120)
  endforeach()
  add_test(NAME no_sdk COMMAND Python3::Interpreter -B "${PROJECT_SOURCE_DIR}/tests/test_no_sdk.py" -v)
endif()

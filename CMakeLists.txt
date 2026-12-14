cmake_minimum_required(VERSION 3.20)
option(DUALSENSE_BUILD_GDEXTENSION "Build the Godot GDExtension" ON)
option(DUALSENSE_BUILD_TESTS "Build the standalone core tests" ON)

if(CMAKE_HOST_APPLE)
    set(CMAKE_OSX_DEPLOYMENT_TARGET "12.3" CACHE STRING "Minimum macOS version")
    if(DUALSENSE_BUILD_GDEXTENSION)
        set(CMAKE_OSX_ARCHITECTURES "arm64;x86_64" CACHE STRING "macOS architectures")
    endif()
endif()

project(godot_dualsense LANGUAGES CXX)
if(APPLE)
    enable_language(OBJCXX)
    set(CMAKE_OBJCXX_STANDARD 17)
    set(CMAKE_OBJCXX_STANDARD_REQUIRED ON)
    set(CMAKE_OBJCXX_EXTENSIONS OFF)
    set(CMAKE_OBJCXX_VISIBILITY_PRESET hidden)
endif()
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_C_VISIBILITY_PRESET hidden)
set(CMAKE_CXX_VISIBILITY_PRESET hidden)
set(CMAKE_VISIBILITY_INLINES_HIDDEN ON)

find_package(Threads REQUIRED)
add_library(dualsense_core STATIC
    src/core/hid_protocol.cpp
    src/core/manager.cpp
    src/core/mock_backend.cpp
)
target_include_directories(dualsense_core PUBLIC src)
target_link_libraries(dualsense_core PRIVATE Threads::Threads)

if(DUALSENSE_BUILD_TESTS)
    enable_testing()
    add_executable(dualsense_core_tests
        tests/cpp/test_main.cpp
        tests/cpp/test_protocol.cpp
        tests/cpp/test_manager.cpp
    )
    target_link_libraries(dualsense_core_tests PRIVATE dualsense_core Threads::Threads)
    add_test(NAME dualsense_core_tests COMMAND dualsense_core_tests)
endif()

if(DUALSENSE_BUILD_GDEXTENSION)
    set(GODOTCPP_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/godot-cpp" CACHE PATH "Pinned godot-cpp checkout")
    add_subdirectory("${GODOTCPP_DIR}" godot-cpp EXCLUDE_FROM_ALL)

    add_library(godot_dualsense SHARED
        src/godot/register_types.cpp
        src/godot/dualsense_singleton.cpp
        src/platform/module_pin.cpp
        src/platform/null_backend.cpp
    )
    target_link_libraries(godot_dualsense PRIVATE dualsense_core godot-cpp)

    if(APPLE)
        target_sources(godot_dualsense PRIVATE src/platform/macos_backend.mm)
        target_compile_options(godot_dualsense PRIVATE $<$<COMPILE_LANGUAGE:OBJCXX>:-fobjc-arc>)
        target_link_options(godot_dualsense PRIVATE -Wl,-dead_strip)
        foreach(framework Foundation GameController CoreHaptics IOKit)
            find_library(${framework}_LIBRARY ${framework} REQUIRED)
            target_link_libraries(godot_dualsense PRIVATE "${${framework}_LIBRARY}")
        endforeach()
        set_target_properties(godot_dualsense PROPERTIES PREFIX "lib" OUTPUT_NAME "godot_dualsense.macos" SUFFIX ".dylib")
    elseif(UNIX OR WIN32)
        include(FetchContent)
        # hidapi 0.14 declares CMake 3.1 support, below CMake 4's policy floor.
        if(CMAKE_VERSION VERSION_GREATER_EQUAL 4 AND
           (NOT DEFINED CMAKE_POLICY_VERSION_MINIMUM OR CMAKE_POLICY_VERSION_MINIMUM VERSION_LESS 3.5))
            set(CMAKE_POLICY_VERSION_MINIMUM 3.5)
        endif()
        set(BUILD_SHARED_LIBS OFF)
        set(HIDAPI_WITH_LIBUSB OFF)
        set(HIDAPI_WITH_HIDRAW ON)
        FetchContent_Declare(hidapi
            GIT_REPOSITORY https://github.com/libusb/hidapi.git
            GIT_TAG d3013f0af3f4029d82872c1a9487ea461a56dee4
        )
        FetchContent_MakeAvailable(hidapi)
        target_sources(godot_dualsense PRIVATE src/platform/hidapi_backend.cpp)
        if(WIN32)
            target_link_libraries(godot_dualsense PRIVATE hidapi::winapi)
            set_target_properties(godot_dualsense PROPERTIES PREFIX "" OUTPUT_NAME "godot_dualsense.windows.x86_64" SUFFIX ".dll")
        else()
            target_link_libraries(godot_dualsense PRIVATE hidapi::hidraw ${CMAKE_DL_LIBS})
            target_link_options(godot_dualsense PRIVATE -Wl,-z,nodelete)
            set_target_properties(godot_dualsense PROPERTIES PREFIX "lib" OUTPUT_NAME "godot_dualsense.linux.x86_64" SUFFIX ".so")
        endif()
    else()
        message(FATAL_ERROR "The DualSense GDExtension requires macOS, Linux, or Windows")
    endif()
endif()

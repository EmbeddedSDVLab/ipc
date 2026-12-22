# Cross-core notification layer (C99).
#
# Standalone:   cmake -S ipc -B build/ipc && cmake --build build/ipc && ctest --test-dir build/ipc
# As subproject: add_subdirectory(ipc) and link the "ipc" target (plus "ipcPosix" on hosts).

cmake_minimum_required(VERSION 3.22)

if (CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(ipc LANGUAGES C CXX)
    set(IPC_TOP_LEVEL ON)
    set(CMAKE_C_STANDARD 99)
    set(CMAKE_C_STANDARD_REQUIRED ON)
    set(CMAKE_C_EXTENSIONS OFF)
    set(CMAKE_CXX_STANDARD 17)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
else ()
    set(IPC_TOP_LEVEL OFF)
endif ()

option(IPC_BUILD_POSIX "Build the POSIX simulation platform" ${IPC_TOP_LEVEL})
option(IPC_BUILD_EXAMPLE "Build the two-core demo" ${IPC_TOP_LEVEL})
option(IPC_BUILD_TESTS "Build the unit tests" ${IPC_TOP_LEVEL})

if (IPC_TOP_LEVEL)
    set(IPC_WARNINGS
        "$<$<COMPILE_LANG_AND_ID:C,GNU,Clang>:-Wall;-Wextra;-Wpedantic;-Werror>")
endif ()

# Core library: depends only on the C standard library and __atomic builtins.
add_library(ipc src/ipc_doorbell.c src/ipc_sender.c src/ipc_receiver.c)
target_include_directories(ipc PUBLIC include)
target_compile_options(ipc PRIVATE ${IPC_WARNINGS})

if (IPC_BUILD_POSIX OR IPC_BUILD_EXAMPLE OR IPC_BUILD_TESTS)
    find_package(Threads REQUIRED)
    add_library(ipcPosix platform/posix/src/ipc_posix.c)
    target_include_directories(ipcPosix PUBLIC platform/posix/include)
    target_link_libraries(ipcPosix PUBLIC ipc Threads::Threads)
    target_compile_options(ipcPosix PRIVATE ${IPC_WARNINGS})
endif ()

if (IPC_BUILD_EXAMPLE)
    add_executable(ipcDemo example/ipc_demo.c)
    target_link_libraries(ipcDemo PRIVATE ipcPosix)
    target_compile_options(ipcDemo PRIVATE ${IPC_WARNINGS})
endif ()

if (IPC_BUILD_TESTS)
    if (NOT TARGET gtest_main)
        set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
        set(IPC_OPENBSW_GTEST_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../libs/3rdparty/googletest)
        if (EXISTS ${IPC_OPENBSW_GTEST_DIR}/CMakeLists.txt)
            # Inside the OpenBSW tree: use its vendored googletest.
            add_subdirectory(
                ${IPC_OPENBSW_GTEST_DIR} ${CMAKE_CURRENT_BINARY_DIR}/googletest EXCLUDE_FROM_ALL)
        else ()
            # Standalone repository: fetch a pinned googletest release.
            include(FetchContent)
            FetchContent_Declare(
                googletest
                URL https://github.com/google/googletest/archive/refs/tags/v1.15.2.tar.gz
                URL_HASH SHA256=7b42b4d6ed48810c5362c265a17faebe90dc2373c885e5216439d37927f02926
                DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
            set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
            FetchContent_MakeAvailable(googletest)
        endif ()
    endif ()
    enable_testing()
    add_subdirectory(test)

    # Configuration tool: schema/rule unit tests and validation of the samples.
    # Needs a Python with PyYAML and jsonschema (select it with -DPython3_EXECUTABLE=...).
    find_package(Python3 COMPONENTS Interpreter)
    if (Python3_FOUND)
        execute_process(
            COMMAND ${Python3_EXECUTABLE} -c "import yaml, jsonschema"
            RESULT_VARIABLE IPC_PYTHON_DEPS_RESULT
            OUTPUT_QUIET ERROR_QUIET)
    endif ()
    if (Python3_FOUND AND IPC_PYTHON_DEPS_RESULT EQUAL 0)
        file(GLOB IPC_CONFIG_EXAMPLES CONFIGURE_DEPENDS
             ${CMAKE_CURRENT_SOURCE_DIR}/config/examples/*.yaml)
        add_test(
            NAME ipcConfigTool
            COMMAND ${Python3_EXECUTABLE} -m unittest discover -s
                    ${CMAKE_CURRENT_SOURCE_DIR}/tools -p "test_*.py")
        add_test(
            NAME ipcConfigExamples
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tools/ipc_config.py
                    --strict --quiet ${IPC_CONFIG_EXAMPLES})
        set_tests_properties(ipcConfigTool ipcConfigExamples PROPERTIES LABELS "ipcConfig")
    else ()
        message(STATUS "ipc: Python with PyYAML and jsonschema not found, config tests skipped")
    endif ()
endif ()

# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 Embedded SDV Lab

add_executable(
    ipcTest src/DoorbellTest.cpp src/SenderTest.cpp src/ReceiverTest.cpp
            src/CrossCoreStressTest.cpp)

target_include_directories(ipcTest PRIVATE include)

target_link_libraries(ipcTest PRIVATE ipc ipcPosix gtest_main)

include(GoogleTest)
gtest_discover_tests(ipcTest PROPERTIES LABELS "ipcTest")

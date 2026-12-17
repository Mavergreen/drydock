cmake_minimum_required(VERSION 3.25)
project(RunnerCheck LANGUAGES C OBJC)
add_executable(runner-check check.m)
target_link_libraries(runner-check PRIVATE "-framework Cocoa" "-framework ApplicationServices" "-framework Security")

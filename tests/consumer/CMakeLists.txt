cmake_minimum_required(VERSION 3.24)
project(kitfs-consumer LANGUAGES CXX)

option(WITH_BROWSER "Exercise the browser package as well as the core" OFF)
find_package(KitFS 0.2 CONFIG REQUIRED COMPONENTS core)
add_executable(read-directory ReadDirectory.cpp)
target_link_libraries(read-directory PRIVATE KitFS::core)

if(WITH_BROWSER)
    find_package(KitFS 0.2 CONFIG REQUIRED COMPONENTS ui)
    kit2d_add_game(browse-directory SOURCES ../../demo/Main.cpp)
    target_link_libraries(browse-directory PRIVATE KitFS::ui)
endif()

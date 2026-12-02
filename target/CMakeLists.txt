cmake_minimum_required(VERSION 3.16)

project(camera_snapshot LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(Threads REQUIRED)

add_executable(camera_snapshot camera_main.cpp)

target_link_libraries(camera_snapshot PRIVATE
    camapi
    socket
    Threads::Threads
)

# Feetech SDK
set(FEETECH_DIR
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/FTServo_Linux/src
)

file(GLOB FEETECH_SOURCES
    "${FEETECH_DIR}/*.cpp"
)

add_library(feetech STATIC ${FEETECH_SOURCES})

target_include_directories(feetech PUBLIC
    ${FEETECH_DIR}
)

# SO-101 test application
add_executable(so101_test so101_main.cpp)

target_link_libraries(so101_test PRIVATE
    feetech
)
cmake_minimum_required(VERSION 3.16)

project(robot_client LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(Threads REQUIRED)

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

# Main application
add_executable(robot_client
    main.cpp
    camera.cpp
)
target_include_directories(robot_client PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/
)
target_link_libraries(robot_client PRIVATE
    feetech
    camapi
    curl
    Threads::Threads
)

# test
add_subdirectory(test)
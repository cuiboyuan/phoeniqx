
add_executable(test_camera_snapshot test_camera_main.cpp)

target_link_libraries(test_camera_snapshot PRIVATE
    camapi
    socket
    Threads::Threads
)

# SO-101 test application
add_executable(test_so101_robot test_so101_main.cpp)

target_link_libraries(test_so101_robot PRIVATE
    feetech
)
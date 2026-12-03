
add_executable(camera_snapshot camera_main.cpp)

target_link_libraries(camera_snapshot PRIVATE
    camapi
    socket
    Threads::Threads
)

# SO-101 test application
add_executable(so101_test so101_main.cpp)

target_link_libraries(so101_test PRIVATE
    feetech
)
cmake_minimum_required(VERSION 3.16)

project(phoeniqx LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# PQX config template substitution
foreach(setting
    PQX_RPI_REMOTE_DIR
    PQX_PRIMARY_POLICY_SERVER_IP
    PQX_PRIMARY_POLICY_SERVER_PORT
    PQX_BACKUP_POLICY_SERVER_IP
    PQX_BACKUP_POLICY_SERVER_PORT
    PQX_CALIBRATION_CONFIG
)
    if(NOT DEFINED ENV{${setting}} OR "$ENV{${setting}}" STREQUAL "")
        message(FATAL_ERROR "Set the ${setting} environment variable before configuring.")
    endif()
    set(${setting} "$ENV{${setting}}")
endforeach()

if(DEFINED ENV{PQX_ROBOT_USB_PORT} AND NOT "$ENV{PQX_ROBOT_USB_PORT}" STREQUAL "")
    set(PQX_ROBOT_USB_PORT "$ENV{PQX_ROBOT_USB_PORT}")
else()
    set(PQX_ROBOT_USB_PORT "/dev/serusb1")
endif()

get_filename_component(PQX_CALIBRATION_CONFIG "${PQX_CALIBRATION_CONFIG}"
    ABSOLUTE BASE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/..")
if(NOT EXISTS "${PQX_CALIBRATION_CONFIG}" OR IS_DIRECTORY "${PQX_CALIBRATION_CONFIG}")
    message(FATAL_ERROR "PQX_CALIBRATION_CONFIG must name an existing calibration file.")
endif()

foreach(setting PQX_RPI_REMOTE_DIR PQX_ROBOT_USB_PORT)
    if(NOT "${${setting}}" MATCHES "^/" OR "${${setting}}" MATCHES "[\"\\\\]")
        message(FATAL_ERROR "${setting} must be an absolute path without quotes, backslashes, or control characters.")
    endif()
    foreach(code RANGE 1 31)
        string(ASCII ${code} control_character)
        string(FIND "${${setting}}" "${control_character}" control_position)
        if(NOT control_position EQUAL -1)
            message(FATAL_ERROR "${setting} must not contain control characters.")
        endif()
    endforeach()
endforeach()

foreach(setting PQX_PRIMARY_POLICY_SERVER_IP PQX_BACKUP_POLICY_SERVER_IP)
    if(NOT "${${setting}}" MATCHES "^([a-zA-Z0-9._:%-]|\\[|\\])+$")
        message(FATAL_ERROR "${setting} contains invalid IP address or hostname characters.")
    endif()
endforeach()
foreach(setting PQX_PRIMARY_POLICY_SERVER_PORT PQX_BACKUP_POLICY_SERVER_PORT)
    if(NOT "${${setting}}" MATCHES "^[1-9][0-9]*$" OR
       "${${setting}}" GREATER 65535)
        message(FATAL_ERROR "${setting} must be an integer from 1 to 65535.")
    endif()
endforeach()

set(PQX_RPI_ROOT "${PQX_RPI_REMOTE_DIR}")
string(REPLACE "&" "&amp;" PQX_RPI_ROOT "${PQX_RPI_ROOT}")
string(REPLACE "<" "&lt;" PQX_RPI_ROOT "${PQX_RPI_ROOT}")
string(REPLACE ">" "&gt;" PQX_RPI_ROOT "${PQX_RPI_ROOT}")
set(PQX_ROBOT_USB_PORT_XML "${PQX_ROBOT_USB_PORT}")
string(REPLACE "&" "&amp;" PQX_ROBOT_USB_PORT_XML "${PQX_ROBOT_USB_PORT_XML}")
string(REPLACE "<" "&lt;" PQX_ROBOT_USB_PORT_XML "${PQX_ROBOT_USB_PORT_XML}")
string(REPLACE ">" "&gt;" PQX_ROBOT_USB_PORT_XML "${PQX_ROBOT_USB_PORT_XML}")
file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/config")
foreach(config robotd.json taskd.json slm.xml)
    configure_file("config/${config}.in" "config/${config}" @ONLY)
endforeach()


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


find_package(Threads REQUIRED)
include(CTest)

add_library(pqx_common STATIC
    common/src/config.cpp
    common/src/ipc.cpp
    common/src/task_store.cpp
)
target_include_directories(pqx_common PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/common/inc
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party
)
target_compile_definitions(pqx_common PUBLIC _QNX_SOURCE)
target_link_libraries(pqx_common PUBLIC Threads::Threads)

add_executable(pqxrobotd robot/src/robotd_main.cpp robot/src/robot_service.cpp)
target_include_directories(pqxrobotd PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/robot/inc)
target_link_libraries(pqxrobotd PRIVATE pqx_common feetech)

add_executable(pqxtaskd task/src/taskd_main.cpp task/src/task_service.cpp task/src/camera.cpp)
target_include_directories(pqxtaskd PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/task/inc)
target_link_libraries(pqxtaskd PRIVATE pqx_common camapi curl)

add_executable(pqxctl ctl/src/ctl_main.cpp)
target_link_libraries(pqxctl PRIVATE pqx_common)

add_executable(robot_client robot_client_main.cpp task/src/camera.cpp)
target_include_directories(robot_client PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/robot/inc
    ${CMAKE_CURRENT_SOURCE_DIR}/task/inc
)
target_link_libraries(robot_client PRIVATE pqx_common feetech camapi curl)

install(TARGETS pqxrobotd pqxtaskd pqxctl robot_client RUNTIME DESTINATION .)
install(FILES
    "${CMAKE_CURRENT_BINARY_DIR}/config/robotd.json"
    "${CMAKE_CURRENT_BINARY_DIR}/config/taskd.json"
    "${CMAKE_CURRENT_BINARY_DIR}/config/slm.xml"
    DESTINATION config
    COMPONENT config
)
install(FILES "${PQX_CALIBRATION_CONFIG}"
    DESTINATION config
    RENAME follower_arm.json
    COMPONENT config
)

# test
# add_subdirectory(test)
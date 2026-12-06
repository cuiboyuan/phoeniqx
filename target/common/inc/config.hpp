#pragma once

#include <string>
#include <vector>

#include "nlohmann/json.hpp"

namespace pqx {

struct AccessConfig {
    unsigned task_uid = 0;
    std::vector<unsigned> control_uids;
};

struct RobotConfig {
    std::string robot_usb_port;
    std::string calibration_config;
    std::string joint_units = "degrees";
    int baud_rate = 1000000;
    int motor_speed = 100;
    int motor_acceleration = 10;
    int fps = 30;
    int task_heartbeat_timeout_ms = 1000;
    AccessConfig access;
};

struct PolicyEndpoint {
    std::string host;
    int port = 8000;
};

struct TaskConfig {
    int overhead_camera_id = -1;
    int wrist_camera_id = -1;
    PolicyEndpoint primary;
    PolicyEndpoint backup{"", 8001};
    int inference_timeout_seconds = 60;
    int max_actions_per_inference = 10;
    int primary_inference_threshold = 10;
    int backup_inference_threshold = 10;
    std::string state_dir;
    AccessConfig access;
};

RobotConfig load_robot_config(const std::string& path);
TaskConfig load_task_config(const std::string& path);
std::string config_argument(int argc, char** argv, const char* program);

} // namespace pqx

#include "config.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <unistd.h>

namespace pqx {
namespace {

using json = nlohmann::json;

json load(const std::string& path)
{
    std::ifstream input(path);
    if (!input) {
        throw std::runtime_error("Cannot open configuration: " + path);
    }
    return json::parse(input);
}

void keys(const json& object, std::initializer_list<const char*> allowed,
          const std::string& location)
{
    if (!object.is_object()) {
        throw std::runtime_error(location + " must be an object");
    }
    for (auto it = object.begin(); it != object.end(); ++it) {
        if (std::none_of(allowed.begin(), allowed.end(),
                         [&](const char* key) { return it.key() == key; })) {
            throw std::runtime_error("Unknown field: " + location + "." + it.key());
        }
    }
}

std::string text(const json& object, const char* key)
{
    const auto& value = object.at(key);
    if (!value.is_string() || value.get<std::string>().empty()) {
        throw std::runtime_error(std::string(key) + " must be a nonempty string");
    }
    return value.get<std::string>();
}

int integer(const json& object, const char* key, int fallback, int min, int max)
{
    auto it = object.find(key);
    if (it == object.end()) {
        return fallback;
    }
    if (!it->is_number_integer()) {
        throw std::runtime_error(std::string(key) + " must be an integer");
    }
    if (it->is_number_unsigned()) {
        const auto value = it->get<std::uint64_t>();
        if (value < static_cast<std::uint64_t>(min) ||
            value > static_cast<std::uint64_t>(max)) {
            throw std::runtime_error(std::string(key) + " is out of range");
        }
        return static_cast<int>(value);
    }
    const auto value = it->get<std::int64_t>();
    if (value < min || value > max) {
        throw std::runtime_error(std::string(key) + " is out of range");
    }
    return static_cast<int>(value);
}

std::string resolved(const std::string& config_path, const std::string& path)
{
    std::filesystem::path value(path);
    if (value.is_relative()) {
        value = std::filesystem::absolute(config_path).parent_path() / value;
    }
    return value.lexically_normal().string();
}

AccessConfig access(const json& parent, bool robot)
{
    AccessConfig result;
    result.task_uid = static_cast<unsigned>(getuid());
    result.control_uids.push_back(static_cast<unsigned>(getuid()));
    if (!parent.contains("access")) {
        return result;
    }
    const auto& value = parent.at("access");
    keys(value, robot ? std::initializer_list<const char*>{"task_uid", "control_uids"}
                      : std::initializer_list<const char*>{"control_uids"}, "access");
    if (robot) {
        result.task_uid = static_cast<unsigned>(integer(
            value, "task_uid", static_cast<int>(getuid()), 0,
            std::numeric_limits<int>::max()));
    }
    if (value.contains("control_uids")) {
        const auto& uids = value.at("control_uids");
        if (!uids.is_array() || uids.empty()) {
            throw std::runtime_error("control_uids must be a nonempty array");
        }
        result.control_uids.clear();
        for (const auto& uid : uids) {
            json field = {{"uid", uid}};
            result.control_uids.push_back(static_cast<unsigned>(integer(
                field, "uid", 0, 0, std::numeric_limits<int>::max())));
        }
    }
    return result;
}

PolicyEndpoint endpoint(const json& value, int default_port)
{
    keys(value, {"host", "port"}, "policy endpoint");
    return {text(value, "host"), integer(value, "port", default_port, 1, 65535)};
}

} // namespace

RobotConfig load_robot_config(const std::string& path)
{
    const auto root = load(path);
    keys(root, {"robot_usb_port", "calibration_config", "joint_units",
                "baud_rate", "motor_speed", "motor_acceleration", "fps",
                "task_heartbeat_timeout_ms", "access"},
         "robot");

    RobotConfig config;
    config.robot_usb_port = text(root, "robot_usb_port");
    config.calibration_config = resolved(path, text(root, "calibration_config"));
    if (root.contains("joint_units")) {
        config.joint_units = text(root, "joint_units");
    }
    if (config.joint_units != "degrees" && config.joint_units != "normalized") {
        throw std::runtime_error("joint_units must be degrees or normalized");
    }
    config.baud_rate = integer(root, "baud_rate", 1000000, 1, 1000000);
    if (config.baud_rate != 9600 && config.baud_rate != 19200 &&
        config.baud_rate != 38400 && config.baud_rate != 57600 &&
        config.baud_rate != 115200 && config.baud_rate != 500000 &&
        config.baud_rate != 1000000) {
        throw std::runtime_error("Unsupported baud_rate");
    }
    config.motor_speed = integer(root, "motor_speed", 100, 1, 65535);
    config.motor_acceleration = integer(root, "motor_acceleration", 10, 1, 255);
    config.fps = integer(root, "fps", 30, 1, 100);
    config.task_heartbeat_timeout_ms = integer(
        root, "task_heartbeat_timeout_ms", 1000, 100, 60000);
    config.access = access(root, true);
    return config;
}

TaskConfig load_task_config(const std::string& path)
{
    const auto root = load(path);
    keys(root, {"cameras", "policy", "max_actions_per_inference",
                "primary_inference_threshold", "backup_inference_threshold",
                "state_dir", "access"}, "task");

    TaskConfig config;
    const auto& cameras = root.at("cameras");
    keys(cameras, {"overhead_id", "wrist_id"}, "cameras");
    config.overhead_camera_id = integer(cameras, "overhead_id", -1, 0, 65535);
    config.wrist_camera_id = integer(cameras, "wrist_id", -1, 0, 65535);
    if (config.overhead_camera_id < 0 || config.wrist_camera_id < 0 ||
        config.overhead_camera_id == config.wrist_camera_id) {
        throw std::runtime_error("Two distinct camera IDs are required");
    }
    const auto& policy = root.at("policy");
    keys(policy, {"primary", "backup", "inference_timeout_seconds"}, "policy");
    config.primary = endpoint(policy.at("primary"), 8000);
    if (policy.contains("backup") && !policy.at("backup").is_null()) {
        config.backup = endpoint(policy.at("backup"), 8001);
    }
    config.inference_timeout_seconds = integer(
        policy, "inference_timeout_seconds", 60, 1, 86400);
    config.max_actions_per_inference = integer(
        root, "max_actions_per_inference", 10, 1, 1024);
    config.primary_inference_threshold = integer(
        root, "primary_inference_threshold", 10, 1, 1024);
    config.backup_inference_threshold = integer(
        root, "backup_inference_threshold", 10, 1, 1024);
    config.state_dir = resolved(path, root.contains("state_dir")
        ? text(root, "state_dir") : "../state");
    config.access = access(root, false);
    return config;
}

std::string config_argument(int argc, char** argv, const char* program)
{
    if (argc == 2 && std::string(argv[1]) == "--help") {
        std::cout << "Usage: " << program << " --config PATH\n";
        return {};
    }
    if (argc != 3 || std::string(argv[1]) != "--config" ||
        std::string(argv[2]).empty()) {
        throw std::runtime_error(std::string("Usage: ") + program + " --config PATH");
    }
    return argv[2];
}

} // namespace pqx

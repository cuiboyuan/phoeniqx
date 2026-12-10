#include <iostream>
#include <string>
#include <chrono>
#include <thread>
#include <csignal>
#include <getopt.h>

#include "camera.hpp"
#include "so101_robot.hpp"
#include "http_policy_client.hpp"

using pqx::Camera;
using pqx::CameraFrame;
using pqx::CameraOrientation;
using pqx::Robot;
using pqx::PolicyClient;
using pqx::JointPositions;
using pqx::EncoderPositions;
using pqx::ActionChunk;
using pqx::json;

struct Config {
    std::string task;
    int overhead_camera_id = -1;
    int wrist_camera_id = -1;

    CameraOrientation overhead_orientation;
    CameraOrientation wrist_orientation;

    std::string policy_server_ip;
    int policy_server_port = 8000;
    std::string backup_policy_server_ip;
    int backup_policy_server_port = 8001;
    bool backup_policy_server_port_explicit = false;
    long inference_timeout = 60;

    std::string calibration_config;
    std::string robot_usb_port;

    int fps = 30;
    int execution_horizon = 10;
    int duration = 1;

    std::string joint_units = "degrees";
    bool joint_units_explicit = false;
    bool execute = false;
};

static volatile std::sig_atomic_t running = 1;

void stop_handler(int)
{
    running = 0;
}

int parse_rotation(const std::string& value)
{
    if (value != "0" &&
        value != "90" &&
        value != "180" &&
        value != "270") {
        throw std::runtime_error(
            "Invalid camera rotation: " + value
        );
    }

    return std::stoi(value);
}

std::string parse_flip(const std::string& value)
{
    if (value != "none" &&
        value != "horizontal" &&
        value != "vertical" &&
        value != "both") {
        throw std::runtime_error(
            "Invalid camera flip: " + value
        );
    }

    return value;
}

Config parse_args(int argc, char** argv)
{
    Config config;

    static const option options[] = {
        {"task", required_argument, nullptr, 't'},
        {"overhead-camera-id", required_argument, nullptr, 'o'},
        {"wrist-camera-id", required_argument, nullptr, 'w'},
        {"overhead-rotation", required_argument, nullptr, 'O'},
        {"overhead-flip", required_argument, nullptr, 'F'},
        {"wrist-rotation", required_argument, nullptr, 'W'},
        {"wrist-flip", required_argument, nullptr, 'V'},
        {"policy-server-ip", required_argument, nullptr, 'i'},
        {"policy-server-port", required_argument, nullptr, 'p'},
        {"backup-policy-server-ip", required_argument, nullptr, 'b'},
        {"backup-policy-server-port", required_argument, nullptr, 'P'},
        {"inference-timeout", required_argument, nullptr, 'T'},
        {"calibration-config", required_argument, nullptr, 'c'},
        {"robot-usb-port", required_argument, nullptr, 'r'},
        {"fps", required_argument, nullptr, 'f'},
        {"execution-horizon", required_argument, nullptr, 'n'},
        {"joint-units", required_argument, nullptr, 'u'},
        {"duration", required_argument, nullptr, 'd'},
        {"execute", no_argument, nullptr, 'e'},
        {"help", no_argument, nullptr, 'h'},
        {nullptr, 0, nullptr, 0}
    };

    int opt;

    while ((opt = getopt_long(
        argc, argv, "", options, nullptr
    )) != -1) {

        switch (opt) {
            case 't':
                config.task = optarg;
                break;

            case 'o':
                config.overhead_camera_id = std::stoi(optarg);
                break;

            case 'w':
                config.wrist_camera_id = std::stoi(optarg);
                break;

            case 'i':
                config.policy_server_ip = optarg;
                break;

            case 'p':
                config.policy_server_port = std::stoi(optarg);
                break;

            case 'b':
                config.backup_policy_server_ip = optarg;
                break;

            case 'P': {
                std::size_t parsed = 0;
                config.backup_policy_server_port = std::stoi(optarg, &parsed);
                if (optarg[parsed] != '\0') {
                    throw std::runtime_error("Invalid backup policy server port");
                }
                config.backup_policy_server_port_explicit = true;
                break;
            }

            case 'T': {
                std::size_t parsed = 0;
                config.inference_timeout = std::stol(optarg, &parsed);
                if (optarg[parsed] != '\0') {
                    throw std::runtime_error("Invalid inference timeout");
                }
                break;
            }

            case 'c':
                config.calibration_config = optarg;
                break;

            case 'r':
                config.robot_usb_port = optarg;
                break;

            case 'f':
                config.fps = std::stoi(optarg);
                break;

            case 'n':
                config.execution_horizon = std::stoi(optarg);
                break;

            case 'u':
                config.joint_units = optarg;
                config.joint_units_explicit = true;
                break;

            case 'd': {
                std::size_t parsed = 0;
                config.duration = std::stoi(optarg, &parsed);
                if (optarg[parsed] != '\0') {
                    throw std::runtime_error("Invalid duration");
                }
                break;
            }

            case 'e':
                config.execute = true;
                break;

            case 'O':
                config.overhead_orientation.rotation = parse_rotation(optarg);
                break;

            case 'F':
                config.overhead_orientation.flip = parse_flip(optarg);
                break;

            case 'W':
                config.wrist_orientation.rotation = parse_rotation(optarg);
                break;

            case 'V':
                config.wrist_orientation.flip = parse_flip(optarg);
                break;

            case 'h':
                std::cout
                    << "--task TEXT\n"
                    << "--overhead-camera-id ID\n"
                    << "--wrist-camera-id ID\n"
                    << "--policy-server-ip IP\n"
                    << "--policy-server-port PORT\n"
                    << "--backup-policy-server-ip IP\n"
                    << "--backup-policy-server-port PORT (default: 8000)\n"
                    << "--inference-timeout SECONDS (default: 60)\n"
                    << "--calibration-config PATH\n"
                    << "--robot-usb-port PATH\n"
                    << "--fps N\n"
                    << "--execution-horizon N\n"
                    << "--joint-units degrees|normalized\n"
                    << "--duration SECONDS (default: 1)\n"
                    << "--execute\n"
                    << "--overhead-rotation 0|90|180|270\n"
                    << "--overhead-flip none|horizontal|vertical|both\n"
                    << "--wrist-rotation 0|90|180|270\n"
                    << "--wrist-flip none|horizontal|vertical|both\n";

                std::exit(0);

            default:
                throw std::runtime_error("Invalid argument");
        }
    }

    if (config.task.empty() ||
        config.overhead_camera_id < 0 ||
        config.wrist_camera_id < 0 ||
        config.overhead_camera_id == config.wrist_camera_id ||
        config.policy_server_ip.empty() ||
        config.policy_server_port < 1 ||
        config.policy_server_port > 65535 ||
        config.backup_policy_server_port < 1 ||
        config.backup_policy_server_port > 65535 ||
        (config.backup_policy_server_port_explicit &&
            config.backup_policy_server_ip.empty()) ||
        config.inference_timeout <= 0 ||
        config.calibration_config.empty() ||
        config.robot_usb_port.empty() ||
        config.fps <= 0 ||
        config.fps > 100 ||
        config.execution_horizon <= 0 ||
        config.duration <= 0) {

        throw std::runtime_error(
            "Missing or invalid arguments. Use --help."
        );
    }

    if (config.joint_units != "degrees" &&
        config.joint_units != "normalized") {

        throw std::runtime_error("Invalid joint units");
    }

    if (config.execute && !config.joint_units_explicit) {
        throw std::runtime_error(
            "Confirm model joint units using --joint-units"
        );
    }

    return config;
}


int main(int argc, char** argv)
{
    std::signal(SIGINT, stop_handler);
    std::signal(SIGTERM, stop_handler);

    if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) {
        std::cerr << "Failed to initialize curl" << std::endl;
        return 1;
    }

    int exit_code = 0;

    try {
        Config config = parse_args(argc, argv);

        Camera overhead(config.overhead_camera_id);
        Camera wrist(config.wrist_camera_id);

        auto units = config.joint_units == "degrees"
            ? Robot::JointUnits::Degrees
            : Robot::JointUnits::Normalized;

        Robot robot(
            config.robot_usb_port,
            config.calibration_config,
            units
        );

        PolicyClient policy(
            config.policy_server_ip,
            config.policy_server_port,
            config.inference_timeout,
            config.backup_policy_server_ip,
            config.backup_policy_server_port
        );

        using Clock = std::chrono::steady_clock;

        auto period = std::chrono::nanoseconds(
            1000000000LL / config.fps
        );

        EncoderPositions start_encoder_positions = robot.read_raw_positions();

        uint64_t observation_id = 0;
        const auto loop_deadline = Clock::now() +
            std::chrono::seconds(config.duration);
        std::cout << "Entering main loop." << std::endl;
        try {
            while (running && Clock::now() < loop_deadline) {

                ++observation_id;

                // 1. Request camera observations concurrently.
                overhead.request_capture();
                wrist.request_capture();

                // 2. Collect calibrated robot positions.
                auto positions = robot.read_calibrated_positions();

                // 3. Retrieve camera observations.
                auto overhead_image = overhead.wait_for_frame();
                auto wrist_image = wrist.wait_for_frame();

                if (!running || Clock::now() >= loop_deadline) {
                    break;
                }

                // 3. Request synchronous policy inference.
                auto start = Clock::now();

                auto actions = policy.infer(
                    observation_id,
                    positions,
                    robot.calibration_config(),
                    config.task,
                    overhead_image,
                    wrist_image,
                    config.overhead_orientation,
                    config.wrist_orientation
                );

                auto latency = std::chrono::duration_cast<
                    std::chrono::milliseconds
                >(Clock::now() - start);

                std::cout
                    << "Observation: " << observation_id
                    << ", inference latency: "
                    << latency.count() << " ms"
                    << ", actions received: "
                    << actions.size()
                    << std::endl;

                // Dry run: display actions without moving motors.
                if (!config.execute) {
                    std::cout
                        << json(actions).dump(2)
                        << std::endl;

                    continue;
                }

                // 4. Execute a subset of the action chunk.
                auto count = std::min(
                    actions.size(),
                    static_cast<std::size_t>(
                        config.execution_horizon
                    )
                );

                for (std::size_t i = 0;
                    i < count && running && Clock::now() < loop_deadline;
                    ++i) {

                    auto deadline = Clock::now() + period;

                    robot.write_calibrated_positions(actions[i]);

                    if (Clock::now() > deadline) {
                        throw std::runtime_error(
                            "Action execution deadline missed"
                        );
                    }

                    std::this_thread::sleep_until(
                        std::min(deadline, loop_deadline)
                    );
                }

                // 5. Repeat with a fresh observation.
            }
        } catch (const std::exception& error) {
            std::cout << "Main loop is interrupted due to an error." << std::endl;
            std::cerr << "Error in main loop: " << error.what() << std::endl;
            exit_code = 1;
        }
        std::cout << "Exiting main loop." << std::endl;

        if (config.execute) {
            std::cout << "Returning to start positions..." << std::endl;
            robot.write_raw_positions(start_encoder_positions);

            const auto deadline = Clock::now() + std::chrono::seconds(60);
            constexpr int position_tolerance = 20;

            while (true) {
                auto current = robot.read_raw_positions();
                bool reached = true;

                for (std::size_t i = 0; i < Robot::NUM_JOINTS; ++i) {
                    if (std::abs(current[i] - start_encoder_positions[i]) >
                        position_tolerance) {
                        reached = false;
                    }
                }

                if (reached) {
                    break;
                }

                if (Clock::now() >= deadline) {
                    throw std::runtime_error(
                        "Timed out returning to start positions; torque was not disabled"
                    );
                }

                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }

            std::cout << "Start positions reached." << std::endl;
            std::cout << "Disabling torque after returning..." << std::endl;
            robot.disable_torque();
            std::cout << "Done." << std::endl;
        }

    } catch (const std::exception& error) {
        std::cerr << "Error: " << error.what() << std::endl;
        exit_code = 1;
    }

    curl_global_cleanup();

    return exit_code;
}
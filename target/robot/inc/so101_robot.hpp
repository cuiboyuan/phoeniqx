#pragma once

#include <array>
#include <algorithm>
#include <cmath>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>

#include "SMS_STS.h"
#include "nlohmann/json.hpp"
#include "joint.hpp"

namespace pqx {

class Robot {
public:
    static constexpr std::size_t NUM_JOINTS = 6;

    enum class JointUnits {
        Degrees,
        Normalized
    };

    Robot(const std::string& port,
          const std::string& calibration_path,
          JointUnits units,
          int baud_rate = 1000000,
          int speed = 100,
          int acceleration = 10)
        : units_(units), speed_(speed), acceleration_(acceleration)
    {
        load_calibration(calibration_path);

        if (!servo_.begin(baud_rate, port.c_str())) {
            throw std::runtime_error(
                "Failed to open robot port: " + port
            );
        }
    }

    ~Robot()
    {
        servo_.end();
    }

    Robot(const Robot&) = delete;
    Robot& operator=(const Robot&) = delete;

    const nlohmann::json& calibration_config() const
    {
        return calibration_config_;
    }

    EncoderPositions read_raw_positions()
    {
        EncoderPositions positions{};

        for (std::size_t i = 0; i < NUM_JOINTS; ++i) {
            int value = servo_.ReadPos(calibration_[i].id);

            if (value < 0 || value > 4095) {
                throw std::runtime_error(
                    "Failed to read joint: " +
                    std::string(JOINT_NAMES[i])
                );
            }

            positions[i] = value;
        }

        return positions;
    }

    JointPositions read_calibrated_positions()
    {
        auto raw = read_raw_positions();
        JointPositions positions{};

        for (std::size_t i = 0; i < NUM_JOINTS; ++i) {
            positions[i] = calibrate(i, raw[i]);
        }

        return positions;
    }

    bool stationary()
    {
        for (const auto& motor : calibration_) {
            const int moving = servo_.ReadMove(motor.id);
            const int speed = servo_.ReadSpeed(motor.id);
            if (moving < 0 || speed < 0) {
                throw std::runtime_error(
                    "Failed to read motor motion state: " +
                    std::to_string(motor.id)
                );
            }
            if (moving != 0 || speed != 0) {
                return false;
            }
        }
        return true;
    }

    void write_calibrated_positions(const JointPositions& positions)
    {
        EncoderPositions targets{};

        for (std::size_t i = 0; i < NUM_JOINTS; ++i) {
            int target = uncalibrate(i, positions[i]);
            targets[i] = target;
        }

        write_raw_positions(targets);
    }

    void write_raw_positions(const EncoderPositions& positions)
    {
        u8 ids[NUM_JOINTS]{};
        s16 targets[NUM_JOINTS]{};
        u16 speeds[NUM_JOINTS]{};
        u8 accelerations[NUM_JOINTS]{};

        for (std::size_t i = 0; i < NUM_JOINTS; ++i) {
            if (positions[i] < 0 || positions[i] > 4095) {
                throw std::runtime_error(
                    "Invalid raw joint target: " +
                    std::string(JOINT_NAMES[i])
                );
            }

            ids[i] = calibration_[i].id;
            targets[i] = static_cast<s16>(positions[i]);
            speeds[i] = static_cast<u16>(speed_);
            accelerations[i] = static_cast<u8>(acceleration_);
        }

        servo_.SyncWritePosEx(
            ids,
            NUM_JOINTS,
            targets,
            speeds,
            accelerations
        );
    }

    void enable_torque()
    {
        for (const auto& motor : calibration_) {
            if (servo_.EnableTorque(motor.id, 1) != 1) {
                throw std::runtime_error(
                    "Failed to enable torque for motor: " +
                    std::to_string(motor.id)
                );
            }
        }
    }

    void disable_torque()
    {
        for (const auto& motor : calibration_) {
            if (servo_.EnableTorque(motor.id, 0) != 1) {
                throw std::runtime_error(
                    "Failed to disable torque for motor: " +
                    std::to_string(motor.id)
                );
            }
        }
    }

private:
    struct Calibration {
        int id;
        int homing_offset;
        int range_min;
        int range_max;
    };

    static constexpr const char* JOINT_NAMES[] = {
        "shoulder_pan",
        "shoulder_lift",
        "elbow_flex",
        "wrist_flex",
        "wrist_roll",
        "gripper"
    };

    SMS_STS servo_;

    JointUnits units_;
    int speed_;
    int acceleration_;

    std::array<Calibration, NUM_JOINTS> calibration_{};
    nlohmann::json calibration_config_;

    void load_calibration(const std::string& path)
    {
        std::ifstream file(path);

        if (!file) {
            throw std::runtime_error(
                "Cannot open calibration file: " + path
            );
        }

        file >> calibration_config_;

        for (std::size_t i = 0; i < NUM_JOINTS; ++i) {
            const auto& joint = calibration_config_.at(JOINT_NAMES[i]);

            auto& c = calibration_[i];

            c.id = joint.at("id");
            c.homing_offset = joint.at("homing_offset");
            c.range_min = joint.at("range_min");
            c.range_max = joint.at("range_max");

            if (c.id != static_cast<int>(i + 1) ||
                c.range_min < 0 ||
                c.range_max > 4095 ||
                c.range_min >= c.range_max ||
                joint.at("drive_mode").get<int>() != 0) {

                throw std::runtime_error(
                    "Invalid or unsupported motor calibration"
                );
            }
        }
    }

    double calibrate(std::size_t i, int raw) const
    {
        const auto& c = calibration_[i];

        double range = c.range_max - c.range_min;
        double mid = (c.range_min + c.range_max) / 2.0;

        double bounded = std::clamp(
            raw, c.range_min, c.range_max
        );

        // Gripper always uses [0, 100].
        if (i == 5) {
            return 100.0 *
                (bounded - c.range_min) / range;
        }

        if (units_ == JointUnits::Degrees) {
            return (raw - mid) * 360.0 / 4095.0;
        }

        // Normalized body joints: [-100, 100].
        return 200.0 *
            (bounded - c.range_min) / range - 100.0;
    }

    int uncalibrate(std::size_t i, double position) const
    {
        if (!std::isfinite(position)) {
            throw std::runtime_error("Invalid joint target");
        }

        const auto& c = calibration_[i];

        double range = c.range_max - c.range_min;
        double mid = (c.range_min + c.range_max) / 2.0;
        double raw;

        if (i == 5) {
            raw = c.range_min + position / 100.0 * range;

        } else if (units_ == JointUnits::Degrees) {
            raw = mid + position * 4095.0 / 360.0;

        } else {
            raw = c.range_min +
                (position + 100.0) / 200.0 * range;
        }

        // // Reject targets outside calibrated limits.
        // if (raw < c.range_min || raw > c.range_max) {
        //     throw std::runtime_error(
        //         std::string(JOINT_NAMES[i]) +
        //         ": target=" + std::to_string(position) +
        //         ", raw_target=" + std::to_string(raw) +
        //         ", allowed_range=[" +
        //         std::to_string(c.range_min) + ", " +
        //         std::to_string(c.range_max) + "]"
        //     );
        // }

        // return static_cast<int>(raw);
        double clamped = std::clamp(
            raw,
            static_cast<double>(c.range_min),
            static_cast<double>(c.range_max)
        );

        if (clamped != raw) {
            std::cerr
                << "[WARNING] " << JOINT_NAMES[i]
                << ": clamped target from "
                << raw << " to " << clamped
                << std::endl;
        }

        return static_cast<int>(std::round(clamped));
    }
};
} // namespace pqx
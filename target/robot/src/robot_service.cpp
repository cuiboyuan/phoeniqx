#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <iostream>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>

#include "config.hpp"
#include "ipc.hpp"
#include "time.hpp"
#include "action_queue.hpp"
#include "so101_robot.hpp"
#include "robot_service.hpp"

namespace {

bool allowed(unsigned uid, const std::vector<unsigned>& uids)
{
    return std::find(uids.begin(), uids.end(), uid) != uids.end();
}

} // namespace

class RobotService::Impl {
public:
    explicit Impl(pqx::RobotConfig config)
        : config_(std::move(config)), worker_(&Impl::run, this)
    {
    }

    ~Impl()
    {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            running_ = false;
        }
        changed_.notify_all();
        worker_.join();
    }

    bool failed() const { return failed_.load(); }

    pqx::json handle(const pqx::json& request, unsigned uid, int scoid)
    {
        const auto command = request.at("command").get<std::string>();
        if (command == "stop") {
            if (uid != config_.access.task_uid &&
                !allowed(uid, config_.access.control_uids)) {
                throw std::runtime_error("Not authorized to stop robot");
            }
        } else if (uid != config_.access.task_uid) {
            throw std::runtime_error("Not authorized to access robot");
        }

        std::lock_guard<std::mutex> lock(mutex_);
        if (command == "status") {
            return status();
        }
        if (command == "stop") {
            if (!ready_) {
                throw std::runtime_error("Robot stop unconfirmed: " + error_);
            }
            const bool return_to_start = request.value("return_to_start", false);
            const bool return_in_progress = return_requested_ || returning_;
            const bool should_return = return_to_start &&
                ((!queue_.task().empty() && !queue_.stopped() && queue_.executing()) ||
                 return_in_progress);
            queue_.stop();
            if (should_return) {
                if (!return_in_progress) {
                    stop_requested_ = false;
                    return_requested_ = true;
                    return_confirmed_ = false;
                    hold_confirmed_ = false;
                }
                changed_.notify_all();
                return {{"state", "returning"}};
            }
            if (return_to_start && return_confirmed_) {
                return {{"state", "idle"}};
            }
            stop_requested_ = true;
            hold_confirmed_ = false;
            changed_.notify_all();
            return {{"state", "stopping"}};
        }
        if (!ready_ || !error_.empty()) {
            throw std::runtime_error(error_.empty() ? "Robot is not ready" : error_);
        }
        if (command == "begin") {
            if (busy_ || stop_requested_ || return_requested_) {
                throw std::runtime_error("Robot is stopping or returning");
            }
            const auto task = request.at("task_id").get<std::string>();
            const auto epoch = request.at("epoch").get<std::uint64_t>();
            const auto deadline = request.at("deadline_ns").get<std::uint64_t>();
            const bool execute = request.at("execute").get<bool>();
            if (deadline <= pqx::monotonic_ns()) {
                throw std::runtime_error("Invalid robot session deadline");
            }
            if (request.contains("calibration") &&
                request.at("calibration") != calibration_) {
                throw std::runtime_error("Robot calibration changed during recovery");
            }
            if (request.contains("joint_units") &&
                request.at("joint_units") != config_.joint_units) {
                throw std::runtime_error("Robot joint units changed during recovery");
            }
            const bool new_task = queue_.task() != task;
            auto start_positions = raw_positions_;
            if (new_task && request.contains("start_positions")) {
                start_positions = request.at("start_positions").get<pqx::EncoderPositions>();
                for (int position : start_positions) {
                    if (position < 0 || position > 4095) {
                        throw std::runtime_error("Invalid saved start position");
                    }
                }
            }
            queue_.begin(task, epoch, deadline, execute);
            owner_scoid_ = scoid;
            heartbeat_ns_ = pqx::monotonic_ns();
            period_ = std::chrono::nanoseconds(1000000000LL / config_.fps);
            held_after_disconnect_ = false;
            if (new_task) {
                start_positions_ = start_positions;
                torque_enabled_ = false;
                return_confirmed_ = false;
            }
            hold_confirmed_ = false;
            changed_.notify_all();
            return status();
        }
        if (command == "heartbeat") {
            if (queue_.task() != request.at("task_id").get<std::string>() ||
                queue_.epoch() != request.at("epoch").get<std::uint64_t>() ||
                scoid != owner_scoid_) {
                throw std::runtime_error("Stale robot heartbeat");
            }
            heartbeat_ns_ = pqx::monotonic_ns();
            return status();
        }
        if (command == "actions") {
            queue_.replace(request.at("task_id").get<std::string>(),
                           request.at("epoch").get<std::uint64_t>(),
                           request.at("sequence").get<std::uint64_t>(),
                           request.at("actions").get<pqx::ActionChunk>(),
                           pqx::monotonic_ns());
            held_after_disconnect_ = false;
            changed_.notify_all();
            return status();
        }
        if (command == "finish") {
            if (queue_.task() != request.at("task_id").get<std::string>() ||
                queue_.epoch() != request.at("epoch").get<std::uint64_t>()) {
                throw std::runtime_error("Stale robot session");
            }
            if (queue_.stopped()) {
                return status();
            }
            const bool live = queue_.executing();
            queue_.stop();
            return_requested_ = live;
            changed_.notify_all();
            return {{"state", live ? "returning" : "idle"}};
        }
        throw std::runtime_error("Unknown robot request");
    }

    void disconnect(int scoid)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (scoid == owner_scoid_ && !queue_.stopped()) {
            queue_.disconnect();
            owner_scoid_ = -1;
            changed_.notify_all();
        }
    }

private:
    pqx::json status() const
    {
        return {
            {"ready", ready_},
            {"error", error_},
            {"task_id", queue_.task()},
            {"connected", queue_.connected()},
            {"remaining", queue_.remaining()},
            {"session_stopped", queue_.stopped()},
            {"hold_confirmed", hold_confirmed_},
            {"returning", return_requested_ || returning_},
            {"return_confirmed", return_confirmed_},
            {"joint_positions", positions_},
            {"raw_positions", raw_positions_},
            {"start_positions", start_positions_},
            {"calibration", calibration_},
            {"joint_units", config_.joint_units}
        };
    }

    void update_feedback(pqx::Robot& robot)
    {
        auto raw = robot.read_raw_positions();
        auto calibrated = robot.read_calibrated_positions();
        std::lock_guard<std::mutex> lock(mutex_);
        raw_positions_ = raw;
        positions_ = calibrated;
    }

    void hold(pqx::Robot& robot)
    {
        const auto before = robot.read_raw_positions();
        robot.write_raw_positions(before);
        const auto deadline = std::chrono::steady_clock::now() +
            std::chrono::seconds(2);
        bool confirmed = false;
        while (std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            const auto after = robot.read_raw_positions();
            bool near = true;
            for (std::size_t i = 0; i < before.size(); ++i) {
                near = near && std::abs(after[i] - before[i]) <= 20;
            }
            if (near && robot.stationary()) {
                confirmed = true;
                break;
            }
        }
        if (!confirmed) {
            throw std::runtime_error("Robot hold could not be confirmed");
        }
        update_feedback(robot);
        std::lock_guard<std::mutex> lock(mutex_);
        hold_confirmed_ = true;
    }

    bool return_to_start(pqx::Robot& robot)
    {
        pqx::EncoderPositions start{};
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!running_ || stop_requested_) {
                return false;
            }
            start = start_positions_;
            if (!torque_enabled_) {
                robot.write_raw_positions(robot.read_raw_positions());
                robot.enable_torque();
                torque_enabled_ = true;
            }
            robot.write_raw_positions(start);
        }
        const auto deadline = std::chrono::steady_clock::now() +
            std::chrono::seconds(60);
        while (std::chrono::steady_clock::now() < deadline) {
            {
                std::lock_guard<std::mutex> lock(mutex_);
                if (!running_ || stop_requested_) {
                    return false;
                }
            }
            auto current = robot.read_raw_positions();
            bool reached = true;
            for (std::size_t i = 0; i < current.size(); ++i) {
                reached = reached && std::abs(current[i] - start[i]) <= 20;
            }
            if (reached) {
                {
                    std::lock_guard<std::mutex> lock(mutex_);
                    if (!running_ || stop_requested_) {
                        return false;
                    }
                    robot.disable_torque();
                    torque_enabled_ = false;
                }
                update_feedback(robot);
                return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        throw std::runtime_error("Timed out returning to start positions");
    }

    void run()
    {
        std::unique_ptr<pqx::Robot> robot;
        try {
            const auto units = config_.joint_units == "degrees"
                ? pqx::Robot::JointUnits::Degrees : pqx::Robot::JointUnits::Normalized;
            robot = std::make_unique<pqx::Robot>(
                config_.robot_usb_port, config_.calibration_config,
                units, config_.baud_rate, config_.motor_speed,
                config_.motor_acceleration);
            hold(*robot);
            {
                std::lock_guard<std::mutex> lock(mutex_);
                calibration_ = robot->calibration_config();
                ready_ = true;
            }
            auto next_action = std::chrono::steady_clock::now();
            while (true) {
                std::optional<pqx::JointPositions> action;
                bool hold_now = false;
                bool return_now = false;
                {
                    std::unique_lock<std::mutex> lock(mutex_);
                    if (!running_) {
                        break;
                    }
                    const auto now_ns = pqx::monotonic_ns();
                    if (!queue_.task().empty() && !queue_.stopped() &&
                        queue_.connected() &&
                        now_ns - heartbeat_ns_ >
                            static_cast<std::uint64_t>(config_.task_heartbeat_timeout_ms) * 1000000) {
                        queue_.disconnect();
                        owner_scoid_ = -1;
                    }
                    if (!queue_.task().empty() && !queue_.stopped() &&
                        now_ns >= queue_.deadline_ns()) {
                        return_requested_ = queue_.connected() && queue_.executing();
                        stop_requested_ = !return_requested_ && queue_.executing();
                        queue_.stop();
                    }
                    if (stop_requested_) {
                        hold_now = true;
                        busy_ = true;
                        stop_requested_ = false;
                        return_requested_ = false;
                    } else if (return_requested_) {
                        return_now = true;
                        busy_ = true;
                        returning_ = true;
                        return_requested_ = false;
                    } else if (!queue_.task().empty() && !queue_.stopped() &&
                               !queue_.connected() && queue_.remaining() == 0 &&
                               queue_.executing() && !held_after_disconnect_) {
                        hold_now = true;
                        busy_ = true;
                        held_after_disconnect_ = true;
                    } else if (std::chrono::steady_clock::now() >= next_action) {
                        action = queue_.next(now_ns);
                        if (action) {
                            if (!torque_enabled_) {
                                robot->write_raw_positions(robot->read_raw_positions());
                                robot->enable_torque();
                            }
                            torque_enabled_ = true;
                            hold_confirmed_ = false;
                            if (pqx::monotonic_ns() >= queue_.deadline_ns()) {
                                queue_.stop();
                                stop_requested_ = true;
                                action.reset();
                            } else {
                                next_action = std::chrono::steady_clock::now() + period_;
                                robot->write_calibrated_positions(*action);
                                if (std::chrono::steady_clock::now() > next_action) {
                                    throw std::runtime_error("Action execution deadline missed");
                                }
                            }
                        }
                    }
                    if (!hold_now && !return_now && !action) {
                        changed_.wait_for(lock, std::chrono::milliseconds(20));
                    }
                }
                if (hold_now) {
                    hold(*robot);
                    std::lock_guard<std::mutex> lock(mutex_);
                    busy_ = false;
                } else if (return_now) {
                    const bool returned = return_to_start(*robot);
                    std::lock_guard<std::mutex> lock(mutex_);
                    busy_ = false;
                    returning_ = false;
                    return_confirmed_ = returned;
                } else if (action) {
                    update_feedback(*robot);
                } else {
                    update_feedback(*robot);
                }
            }
            hold(*robot);
        } catch (const std::exception& error) {
            if (robot) {
                try {
                    hold(*robot);
                } catch (const std::exception& hold_error) {
                    std::cerr << "Robot hold failed: " << hold_error.what() << std::endl;
                }
            }
            std::cerr << "Robot fault; stop unconfirmed: " << error.what() << std::endl;
            std::lock_guard<std::mutex> lock(mutex_);
            ready_ = false;
            hold_confirmed_ = false;
            error_ = error.what();
            queue_.stop();
            failed_.store(true);
        }
    }

    pqx::RobotConfig config_;
    mutable std::mutex mutex_;
    std::condition_variable changed_;
    pqx::ActionQueue queue_;
    bool running_ = true;
    std::atomic<bool> failed_{false};
    bool ready_ = false;
    bool busy_ = false;
    bool stop_requested_ = false;
    bool return_requested_ = false;
    bool returning_ = false;
    bool return_confirmed_ = false;
    bool held_after_disconnect_ = false;
    bool hold_confirmed_ = false;
    bool torque_enabled_ = false;
    int owner_scoid_ = -1;
    std::uint64_t heartbeat_ns_ = 0;
    std::chrono::nanoseconds period_{33333333};
    pqx::JointPositions positions_{};
    pqx::EncoderPositions raw_positions_{};
    pqx::EncoderPositions start_positions_{};
    pqx::json calibration_;
    std::string error_;
    std::thread worker_;
};

RobotService::RobotService(pqx::RobotConfig config)
    : impl_(std::make_unique<Impl>(std::move(config)))
{
}

RobotService::~RobotService() = default;

bool RobotService::failed() const
{
    return impl_->failed();
}

pqx::json RobotService::handle(const pqx::json& request, unsigned uid, int scoid)
{
    return impl_->handle(request, uid, scoid);
}

void RobotService::disconnect(int scoid)
{
    impl_->disconnect(scoid);
}

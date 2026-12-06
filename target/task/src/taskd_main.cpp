#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <condition_variable>
#include <iostream>
#include <memory>
#include <mutex>
#include <thread>

#include "camera.hpp"
#include "config.hpp"
#include "ipc.hpp"
#include "service_names.hpp"
#include "task_store.hpp"
#include "time.hpp"
#include "http_policy_client.hpp"

namespace {

volatile std::sig_atomic_t signal_received = 0;
void signal_handler(int) { signal_received = 1; }

bool allowed(unsigned uid, const std::vector<unsigned>& uids)
{
    return std::find(uids.begin(), uids.end(), uid) != uids.end();
}

pqx::CameraOrientation orientation(const pqx::json& request, const char* name)
{
    const auto value = request.value(name, pqx::json::object());
    pqx::CameraOrientation result;
    result.rotation = value.value("rotation", 0);
    result.flip = value.value("flip", std::string("none"));
    if ((result.rotation != 0 && result.rotation != 90 &&
         result.rotation != 180 && result.rotation != 270) ||
        (result.flip != "none" && result.flip != "horizontal" &&
         result.flip != "vertical" && result.flip != "both")) {
        throw std::runtime_error(std::string("Invalid ") + name + " orientation");
    }
    return result;
}

class TaskService {
public:
    explicit TaskService(pqx::TaskConfig config)
        : config_(std::move(config)), store_(config_.state_dir),
          boot_(pqx::boot_marker(config_.state_dir)), worker_(&TaskService::run, this),
          monitor_(&TaskService::monitor, this)
    {
    }

    ~TaskService()
    {
        running_.store(false);
        cancelled_.store(true);
        changed_.notify_all();
        worker_.join();
        monitor_.join();
    }

    pqx::json handle(const pqx::json& request, unsigned uid)
    {
        if (!allowed(uid, config_.access.control_uids)) {
            throw std::runtime_error("Not authorized to control tasks");
        }
        const auto command = request.at("command").get<std::string>();
        if (command == "status") {
            auto state = store_.read();
            pqx::json result = {{"task", state ? *state : pqx::json(nullptr)},
                                {"robot_connected", robot_connected_.load()},
                                {"state_fault", state_fault_.load()}};
            try {
                result["robot"] = robot_call({{"command", "status"}});
            } catch (const std::exception& error) {
                result["robot"] = nullptr;
                result["robot_error"] = error.what();
                result["stop_unconfirmed"] = true;
            }
            return result;
        }
        if (command == "stop") {
            cancelled_.store(true);
            std::string robot_error;
            try {
                robot_call({{"command", "stop"}});
            } catch (const std::exception& error) {
                robot_error = error.what();
            }
            const bool stopped = store_.stop();
            state_fault_.store(false);
            changed_.notify_all();
            if (!robot_error.empty()) {
                throw std::runtime_error(
                    "Task cancellation recorded, robot stop unconfirmed: " + robot_error);
            }
            return {{"state", stopped ? "stopping" : "idle"}};
        }
        if (command != "start") {
            throw std::runtime_error("Unknown task request");
        }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (worker_busy_) {
                throw std::runtime_error("A task is still stopping");
            }
        }
        const auto task = request.at("task").get<std::string>();
        const auto duration = request.value("duration", 1);
        const bool execute = request.value("execute", false);
        if (task.empty() || task.size() > 4096 ||
            task.find_first_not_of(" \t\r\n") == std::string::npos ||
            duration <= 0 || duration > 86400) {
            throw std::runtime_error("Invalid task or duration");
        }
        const auto overhead = orientation(request, "overhead");
        const auto wrist = orientation(request, "wrist");
        const auto previous = store_.read();
        const auto revision = previous
            ? previous->value("control_revision", std::uint64_t(0)) : 0;
        const auto robot = robot_call({{"command", "status"}});
        if (!robot.value("ready", false)) {
            throw std::runtime_error("Robot is not ready");
        }
        const auto units = robot.at("joint_units").get<std::string>();
        if (execute && request.contains("joint_units") &&
            request.at("joint_units") != units) {
            throw std::runtime_error("Robot joint units do not match request");
        }
        const auto id = pqx::PolicyClient::make_run_id();
        const auto deadline = pqx::monotonic_ns() +
            static_cast<std::uint64_t>(duration) * 1000000000ULL;
        pqx::json state = {
            {"status", "active"}, {"task_id", id}, {"run_id", id},
            {"task", task}, {"execute", execute}, {"deadline_ns", deadline},
            {"boot", boot_}, {"epoch", 0}, {"sequence", 0}, {"observation_id", 0},
            {"backup", false}, {"joint_units", units},
            {"calibration", robot.at("calibration")},
            {"start_positions", robot.at("raw_positions")},
            {"overhead", {{"rotation", overhead.rotation}, {"flip", overhead.flip}}},
            {"wrist", {{"rotation", wrist.rotation}, {"flip", wrist.flip}}}
        };
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (worker_busy_) {
                throw std::runtime_error("A task is still stopping");
            }
            if (state_fault_.load()) {
                throw std::runtime_error("Task state fault; stop before starting a new task");
            }
            try {
                store_.start(state, revision);
            } catch (const pqx::TaskPersistenceError&) {
                cancelled_.store(true);
                state_fault_.store(true);
                throw;
            }
            cancelled_.store(false);
        }
        changed_.notify_all();
        return {{"task_id", id}, {"state", "accepted"}};
    }

private:
    pqx::json robot_call(const pqx::json& request)
    {
        std::lock_guard<std::mutex> lock(robot_mutex_);
        try {
            if (!robot_) {
                robot_ = std::make_unique<pqx::IpcClient>(pqx::ROBOT_SERVICE);
            }
            return robot_->call(request);
        } catch (const std::exception&) {
            robot_.reset();
            throw;
        }
    }

    bool active(const std::string& id)
    {
        auto state = store_.read();
        return state && state->value("status", "") == "active" &&
            state->value("task_id", "") == id;
    }

    void fail(const std::string& id, const std::string& message)
    {
        cancelled_.store(true);
        std::string stop_error;
        try {
            robot_call({{"command", "stop"}});
        } catch (const std::exception& error) {
            stop_error = error.what();
        }
        try {
            store_.update(id, [&](pqx::json& state) {
                state["status"] = "failed";
                state["error"] = message;
                if (!stop_error.empty()) {
                    state["stop_error"] = stop_error;
                }
            });
        } catch (const std::exception& error) {
            std::cerr << "Cannot record task failure: " << error.what() << '\n';
        }
        std::cerr << "Task failed: " << message << '\n';
    }

    void session(pqx::json& state)
    {
        const auto id = state.at("task_id").get<std::string>();
        std::uint64_t epoch = 0;
        store_.update(id, [&](pqx::json& saved) {
            epoch = saved.at("epoch").get<std::uint64_t>() + 1;
            saved["epoch"] = epoch;
        });
        state["epoch"] = epoch;
        store_.while_active(id, [&] {
            robot_call({
                {"command", "begin"}, {"task_id", id}, {"epoch", epoch},
                {"deadline_ns", state.at("deadline_ns")},
                {"execute", state.at("execute")},
                {"calibration", state.at("calibration")},
                {"joint_units", state.at("joint_units")},
                {"start_positions", state.at("start_positions")}
            });
        });
        {
            std::lock_guard<std::mutex> lock(mutex_);
            session_id_ = id;
            session_epoch_ = epoch;
        }
        robot_lost_.store(false);
        robot_connected_.store(true);
    }

    void execute(pqx::json state)
    {
        const auto id = state.at("task_id").get<std::string>();
        const auto deadline = state.at("deadline_ns").get<std::uint64_t>();
        if (state.value("boot", "") != boot_ || deadline <= pqx::monotonic_ns()) {
            fail(id, "Task cannot resume after reboot or its duration has elapsed");
            return;
        }
        cancelled_.store(false);
        robot_lost_.store(true);
        pqx::Camera overhead(config_.overhead_camera_id);
        pqx::Camera wrist(config_.wrist_camera_id);
        pqx::PolicyClient policy(
            config_.primary.host, config_.primary.port,
            config_.inference_timeout_seconds, config_.backup.host, config_.backup.port,
            state.at("run_id").get<std::string>(),
            [&] { return cancelled_.load() || robot_lost_.load() ||
                         pqx::monotonic_ns() >= deadline; });
        bool connected = false;
        while (running_.load() && !cancelled_.load() &&
               pqx::monotonic_ns() < deadline) {
            if (!active(id)) {
                cancelled_.store(true);
                break;
            }
            if (!connected || robot_lost_.load()) {
                robot_connected_.store(false);
                try {
                    session(state);
                    connected = true;
                } catch (const std::exception& error) {
                    std::cerr << "Waiting for robot: " << error.what() << '\n';
                    std::this_thread::sleep_for(std::chrono::milliseconds(250));
                    continue;
                }
            }
            pqx::json robot;
            try {
                robot = robot_call({{"command", "status"}});
            } catch (const std::exception& error) {
                std::cerr << "Robot connection lost: " << error.what() << '\n';
                connected = false;
                robot_lost_.store(true);
                continue;
            }
            if (!robot.value("ready", false)) {
                fail(id, robot.value("error", "Robot is not ready"));
                return;
            }
            const bool backup = state.at("backup").get<bool>();
            const int threshold = backup ? config_.backup_inference_threshold
                                         : config_.primary_inference_threshold;
            if (robot.at("remaining").get<int>() >= threshold) {
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
                continue;
            }
            const auto observed_ns = pqx::monotonic_ns();
            pqx::CameraFrame top;
            pqx::CameraFrame hand;
            try {
                overhead.request_capture();
                wrist.request_capture();
                robot = robot_call({{"command", "status"}});
                auto interrupted = [&] {
                    return cancelled_.load() || robot_lost_.load() ||
                        pqx::monotonic_ns() >= deadline;
                };
                top = overhead.wait_for_frame(interrupted);
                hand = wrist.wait_for_frame(interrupted);
            } catch (const std::exception&) {
                overhead.cancel_capture();
                wrist.cancel_capture();
                if (cancelled_.load() || pqx::monotonic_ns() >= deadline) {
                    break;
                }
                if (robot_lost_.load()) {
                    connected = false;
                    continue;
                }
                throw;
            }
            std::uint64_t observation = 0;
            store_.update(id, [&](pqx::json& saved) {
                observation = saved.at("observation_id").get<std::uint64_t>() + 1;
                saved["observation_id"] = observation;
            });
            pqx::ActionChunk actions;
            try {
                actions = policy.infer_selected(
                    backup, observation, robot.at("joint_positions").get<pqx::JointPositions>(),
                    state.at("calibration"), state.at("task").get<std::string>(), top, hand,
                    orientation(state, "overhead"), orientation(state, "wrist"));
                if (pqx::monotonic_ns() - observed_ns >
                    static_cast<std::uint64_t>(config_.inference_timeout_seconds) * 1000000000ULL) {
                    throw std::runtime_error("Inference observation expired");
                }
            } catch (const std::exception& error) {
                if (cancelled_.load() || pqx::monotonic_ns() >= deadline) {
                    break;
                }
                if (robot_lost_.load()) {
                    connected = false;
                    continue;
                }
                if (!backup && !config_.backup.host.empty()) {
                    store_.update(id, [](pqx::json& saved) { saved["backup"] = true; });
                    state["backup"] = true;
                    std::cerr << "Primary inference failed: " << error.what()
                              << "; switching to backup\n";
                    continue;
                }
                fail(id, error.what());
                return;
            }
            if (cancelled_.load() || robot_lost_.load() ||
                pqx::monotonic_ns() >= deadline || !active(id)) {
                continue;
            }
            if (!state.at("execute").get<bool>()) {
                std::cout << pqx::json(actions).dump(2) << std::endl;
                continue;
            }
            actions.resize(std::min(actions.size(),
                static_cast<std::size_t>(config_.max_actions_per_inference)));
            std::uint64_t sequence = 0;
            store_.update(id, [&](pqx::json& saved) {
                sequence = saved.at("sequence").get<std::uint64_t>() + 1;
                saved["sequence"] = sequence;
            });
            try {
                store_.while_active(id, [&] {
                    robot_call({{"command", "actions"}, {"task_id", id},
                                {"epoch", state.at("epoch")}, {"sequence", sequence},
                                {"actions", actions}});
                });
            } catch (const std::exception& error) {
                std::cerr << "Action submission failed: " << error.what() << '\n';
                connected = false;
                robot_lost_.store(true);
            }
        }
        robot_connected_.store(false);
        if (running_.load() && !cancelled_.load() && active(id)) {
            try {
                robot_call({{"command", "finish"}, {"task_id", id},
                            {"epoch", state.at("epoch")}});
                if (state.at("execute").get<bool>()) {
                    const auto return_deadline = pqx::monotonic_ns() + 65000000000ULL;
                    bool returned = false;
                    while (running_.load() && !cancelled_.load() &&
                           pqx::monotonic_ns() < return_deadline) {
                        const auto robot = robot_call({{"command", "status"}});
                        if (!robot.value("ready", false)) {
                            throw std::runtime_error(robot.value("error", "Robot fault"));
                        }
                        if (robot.value("return_confirmed", false)) {
                            returned = true;
                            break;
                        }
                        std::this_thread::sleep_for(std::chrono::milliseconds(100));
                    }
                    if (!returned) {
                        throw std::runtime_error("Return to start was not confirmed");
                    }
                }
                store_.update(id, [](pqx::json& saved) { saved["status"] = "completed"; });
            } catch (const std::exception& error) {
                fail(id, std::string("Task completion unconfirmed: ") + error.what());
            }
        }
    }

    void run()
    {
        while (running_.load()) {
            try {
                auto state = store_.read();
                if (!state || state->value("status", "") != "active") {
                    std::unique_lock<std::mutex> lock(mutex_);
                    changed_.wait_for(lock, std::chrono::milliseconds(100));
                    continue;
                }
                {
                    std::unique_lock<std::mutex> lock(mutex_);
                    if (state_fault_.load()) {
                        changed_.wait_for(lock, std::chrono::milliseconds(250));
                        continue;
                    }
                    worker_busy_ = true;
                }
                try {
                    execute(*state);
                } catch (const std::exception& error) {
                    if (!cancelled_.load()) {
                        fail(state->value("task_id", ""), error.what());
                    }
                }
                {
                    std::lock_guard<std::mutex> lock(mutex_);
                    worker_busy_ = false;
                    session_id_.clear();
                }
            } catch (const std::exception& error) {
                std::cerr << "Task-state error: " << error.what() << '\n';
                std::this_thread::sleep_for(std::chrono::milliseconds(250));
            }
        }
    }

    void monitor()
    {
        while (running_.load()) {
            std::string id;
            std::uint64_t epoch = 0;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                id = session_id_;
                epoch = session_epoch_;
            }
            if (!id.empty()) {
                try {
                    if (!active(id)) {
                        cancelled_.store(true);
                    } else {
                        robot_call({{"command", "heartbeat"}, {"task_id", id},
                                    {"epoch", epoch}});
                    }
                } catch (const std::exception& error) {
                    robot_lost_.store(true);
                    robot_connected_.store(false);
                    std::cerr << "Robot heartbeat failed: " << error.what() << '\n';
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
        }
    }

    pqx::TaskConfig config_;
    pqx::TaskStore store_;
    std::string boot_;
    std::atomic<bool> running_{true};
    std::atomic<bool> cancelled_{false};
    std::atomic<bool> robot_lost_{true};
    std::atomic<bool> robot_connected_{false};
    std::atomic<bool> state_fault_{false};
    std::mutex mutex_;
    std::condition_variable changed_;
    bool worker_busy_ = false;
    std::string session_id_;
    std::uint64_t session_epoch_ = 0;
    std::mutex robot_mutex_;
    std::unique_ptr<pqx::IpcClient> robot_;
    std::thread worker_;
    std::thread monitor_;
};

} // namespace

int main(int argc, char** argv)
{
    try {
        const auto path = pqx::config_argument(argc, argv, "pqxtaskd");
        if (path.empty()) {
            return 0;
        }
        if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) {
            throw std::runtime_error("Failed to initialize curl");
        }
        std::signal(SIGINT, signal_handler);
        std::signal(SIGTERM, signal_handler);
        std::atomic<bool> running{true};
        {
            TaskService task(pqx::load_task_config(path));
            pqx::IpcServer server(pqx::TASK_SERVICE);
            std::thread signals([&] {
                while (running.load() && !signal_received) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(100));
                }
                running.store(false);
            });
            try {
                server.serve(running, [&](const pqx::json& request, unsigned uid, int) {
                    return task.handle(request, uid);
                });
            } catch (...) {
                running.store(false);
                signals.join();
                throw;
            }
            running.store(false);
            signals.join();
        }
        curl_global_cleanup();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "pqxtaskd: " << error.what() << '\n';
        return 1;
    }
}

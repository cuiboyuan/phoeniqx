#include <atomic>
#include <chrono>
#include <csignal>
#include <iostream>
#include <thread>

#include "config.hpp"
#include "ipc.hpp"
#include "service_names.hpp"
#include "robot_service.hpp"

namespace {

volatile std::sig_atomic_t signal_received = 0;
void signal_handler(int) { signal_received = 1; }

} // namespace

int main(int argc, char** argv)
{
    try {
        const auto path = pqx::config_argument(argc, argv, "pqxrobotd");
        if (path.empty()) {
            return 0;
        }
        std::signal(SIGINT, signal_handler);
        std::signal(SIGTERM, signal_handler);
        std::atomic<bool> running{true};
        RobotService robot(pqx::load_robot_config(path));
        pqx::IpcServer server(pqx::ROBOT_SERVICE);
        std::thread signals([&] {
            while (running.load() && !signal_received && !robot.failed()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
            running.store(false);
        });
        try {
            server.serve(running,
                [&](const pqx::json& request, unsigned uid, int scoid) {
                    return robot.handle(request, uid, scoid);
                },
                [&](int scoid) { robot.disconnect(scoid); });
        } catch (...) {
            running.store(false);
            signals.join();
            throw;
        }
        running.store(false);
        signals.join();
        return robot.failed() ? 1 : 0;
    } catch (const std::exception& error) {
        std::cerr << "pqxrobotd: " << error.what() << std::endl;
        return 1;
    }
}

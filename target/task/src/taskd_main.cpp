#include <atomic>
#include <chrono>
#include <csignal>
#include <iostream>
#include <thread>

#include <curl/curl.h>

#include "config.hpp"
#include "ipc.hpp"
#include "service_names.hpp"
#include "task_service.hpp"

namespace {

volatile std::sig_atomic_t signal_received = 0;
void signal_handler(int) { signal_received = 1; }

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
        std::cerr << "pqxtaskd: " << error.what() << std::endl;
        return 1;
    }
}

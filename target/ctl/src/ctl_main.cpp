#include <charconv>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>

#include <getopt.h>
#include <process.h>

#include "config.hpp"
#include "ipc.hpp"
#include "service_names.hpp"
#include "task_store.hpp"

namespace {

void usage()
{
    std::cout
        << "Usage:\n"
        << "  pqxctl start --task TEXT --duration SECONDS\n"
        << "    [--overhead-rotation 0|90|180|270]\n"
        << "    [--overhead-flip none|horizontal|vertical|both]\n"
        << "    [--wrist-rotation 0|90|180|270]\n"
        << "    [--wrist-flip none|horizontal|vertical|both]\n"
        << "    [--dry-run] (default: live execution)\n"
        << "  pqxctl stop [--task-config PATH]\n"
        << "  pqxctl status\n";
}

int number(const char* text, const char* option)
{
    const std::string value(text);
    int result = 0;
    const auto parsed = std::from_chars(value.data(), value.data() + value.size(), result);
    if (parsed.ec != std::errc() || parsed.ptr != value.data() + value.size()) {
        throw std::runtime_error(std::string("Invalid value for ") + option);
    }
    return result;
}

pqx::json parse_start(int argc, char** argv)
{
    pqx::json request = {
        {"command", "start"}, {"task", ""}, {"execute", true},
        {"overhead", {{"rotation", 0}, {"flip", "none"}}},
        {"wrist", {{"rotation", 0}, {"flip", "none"}}}
    };
    const option options[] = {
        {"task", required_argument, nullptr, 't'},
        {"duration", required_argument, nullptr, 'd'},
        {"dry-run", no_argument, nullptr, 'e'},
        {"overhead-rotation", required_argument, nullptr, 'o'},
        {"overhead-flip", required_argument, nullptr, 'f'},
        {"wrist-rotation", required_argument, nullptr, 'w'},
        {"wrist-flip", required_argument, nullptr, 'v'},
        {"help", no_argument, nullptr, 'h'},
        {nullptr, 0, nullptr, 0}
    };
    optind = 1;
    int opt;
    while ((opt = getopt_long(argc, argv, "", options, nullptr)) != -1) {
        switch (opt) {
        case 't': request["task"] = optarg; break;
        case 'd': request["duration"] = number(optarg, "--duration"); break;
        case 'e': request["execute"] = false; break;
        case 'o': request["overhead"]["rotation"] = number(optarg, "--overhead-rotation"); break;
        case 'f': request["overhead"]["flip"] = optarg; break;
        case 'w': request["wrist"]["rotation"] = number(optarg, "--wrist-rotation"); break;
        case 'v': request["wrist"]["flip"] = optarg; break;
        case 'h': usage(); return nullptr;
        default: throw std::runtime_error("Invalid start argument");
        }
    }
    if (optind != argc || request.at("task").get<std::string>().empty()) {
        throw std::runtime_error("A task description is required");
    }
    if (!request.contains("duration")) {
        throw std::runtime_error("--duration is required");
    }
    return request;
}

std::string task_config_path(const std::string& override_path)
{
    if (!override_path.empty()) {
        return override_path;
    }
    const char* executable = _cmdname(nullptr);
    if (!executable) {
        throw std::runtime_error("Cannot locate pqxctl; use --task-config");
    }
    return (std::filesystem::path(executable).parent_path() /
            "config" / "taskd.json").string();
}

void fallback_stop(const std::string& path)
{
    std::string state_error;
    try {
        const auto config = pqx::load_task_config(task_config_path(path));
        pqx::TaskStore store(config.state_dir);
        store.stop();
    } catch (const std::exception& error) {
        state_error = error.what();
    }
    std::string robot_error;
    try {
        pqx::IpcClient robot(pqx::ROBOT_SERVICE);
        robot.call({{"command", "stop"}, {"return_to_start", true}});
    } catch (const std::exception& error) {
        robot_error = error.what();
    }
    if (!state_error.empty() || !robot_error.empty()) {
        throw std::runtime_error(
            "Fallback stop incomplete; cancellation state: " +
            (state_error.empty() ? std::string("recorded") : state_error) +
            "; robot: " +
            (robot_error.empty() ? std::string("stop requested") : robot_error));
    }
    std::cout << "Task cancellation recorded; robot stop and return requested." << std::endl;
}

} // namespace

int main(int argc, char** argv)
{
    try {
        if (argc < 2) {
            usage();
            return 1;
        }
        const std::string command = argv[1];
        if (command == "--help" || command == "help") {
            usage();
            return 0;
        }
        if (command == "start") {
            auto request = parse_start(argc - 1, argv + 1);
            if (request.is_null()) {
                return 0;
            }
            pqx::IpcClient task(pqx::TASK_SERVICE);
            std::cout << task.call(request).dump(2) << '\n';
        } else if (command == "status") {
            if (argc != 2) {
                throw std::runtime_error("status takes no arguments");
            }
            pqx::IpcClient task(pqx::TASK_SERVICE);
            std::cout << task.call({{"command", "status"}}).dump(2) << '\n';
        } else if (command == "stop") {
            std::string path;
            if (argc == 4 && std::string(argv[2]) == "--task-config") {
                path = argv[3];
            } else if (argc != 2) {
                throw std::runtime_error("Invalid stop arguments");
            }
            try {
                pqx::IpcClient task(pqx::TASK_SERVICE);
                std::cout << task.call({{"command", "stop"}}).dump(2) << '\n';
            } catch (const pqx::IpcTransportError&) {
                fallback_stop(path);
            }
        } else {
            throw std::runtime_error("Unknown command");
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "pqxctl: " << error.what() << std::endl;
        return 1;
    }
}

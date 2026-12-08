#pragma once

#include <memory>

#include "config.hpp"
#include "ipc.hpp"

class TaskService {
public:
    explicit TaskService(pqx::TaskConfig config);
    ~TaskService();

    TaskService(const TaskService&) = delete;
    TaskService& operator=(const TaskService&) = delete;

    pqx::json handle(const pqx::json& request, unsigned uid);

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

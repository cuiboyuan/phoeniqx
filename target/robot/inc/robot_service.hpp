#pragma once

#include <memory>

#include "config.hpp"
#include "ipc.hpp"

class RobotService {
public:
    explicit RobotService(pqx::RobotConfig config);
    ~RobotService();

    RobotService(const RobotService&) = delete;
    RobotService& operator=(const RobotService&) = delete;

    bool failed() const;
    pqx::json handle(const pqx::json& request, unsigned uid, int scoid);
    void disconnect(int scoid);

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

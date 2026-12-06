#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <stdexcept>
#include <string>

#include <sys/dispatch.h>

#include "nlohmann/json.hpp"

namespace pqx {

using json = nlohmann::json;

class IpcTransportError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

class IpcRemoteError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

class IpcClient {
public:
    explicit IpcClient(const char* service);
    ~IpcClient();
    IpcClient(const IpcClient&) = delete;
    IpcClient& operator=(const IpcClient&) = delete;

    json call(const json& request, int timeout_ms = 1000);
    int connection() const { return connection_; }

private:
    int connection_ = -1;
};

class IpcServer {
public:
    using Handler = std::function<json(const json&, unsigned, int)>;
    using Disconnect = std::function<void(int)>;

    explicit IpcServer(const char* service);
    ~IpcServer();
    IpcServer(const IpcServer&) = delete;
    IpcServer& operator=(const IpcServer&) = delete;

    void serve(const std::atomic<bool>& running, const Handler& handler,
               const Disconnect& disconnect = {});

private:
    name_attach_t* attachment_ = nullptr;
};

} // namespace pqx

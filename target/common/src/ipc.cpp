#include "ipc.hpp"

#include <cerrno>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <vector>

#include <sys/iomsg.h>
#include <sys/neutrino.h>

namespace pqx {
namespace {

constexpr std::uint16_t MESSAGE_TYPE = _IO_MAX + 1;
constexpr std::uint16_t VERSION = 1;
constexpr std::size_t MAX_PAYLOAD = 262144;

struct Header {
    std::uint16_t type;
    std::uint16_t version;
    std::uint32_t length;
};

std::vector<char> encode(const json& value)
{
    const auto body = value.dump();
    if (body.size() > MAX_PAYLOAD) {
        throw std::runtime_error("IPC message is too large");
    }
    Header header{MESSAGE_TYPE, VERSION, static_cast<std::uint32_t>(body.size())};
    std::vector<char> data(sizeof(header) + body.size());
    std::memcpy(data.data(), &header, sizeof(header));
    std::memcpy(data.data() + sizeof(header), body.data(), body.size());
    return data;
}

json decode(const char* data, std::size_t size)
{
    if (size < sizeof(Header)) {
        throw std::runtime_error("Short IPC message");
    }
    Header header{};
    std::memcpy(&header, data, sizeof(header));
    if (header.type != MESSAGE_TYPE || header.version != VERSION ||
        header.length > MAX_PAYLOAD || sizeof(header) + header.length != size) {
        throw std::runtime_error("Invalid IPC message header");
    }
    return json::parse(data + sizeof(header), data + size);
}

IpcTransportError system_error(const std::string& action)
{
    return IpcTransportError(action + ": " + std::strerror(errno));
}

} // namespace

IpcClient::IpcClient(const char* service)
{
    connection_ = name_open(service, _NAME_FLAG_COF_CLOEXEC);
    if (connection_ == -1) {
        throw system_error(std::string("Cannot connect to ") + service);
    }
}

IpcClient::~IpcClient()
{
    if (connection_ != -1) {
        name_close(connection_);
    }
}

json IpcClient::call(const json& request, int timeout_ms)
{
    const auto message = encode(request);
    std::vector<char> reply(sizeof(Header) + MAX_PAYLOAD);
    const std::uint64_t timeout = static_cast<std::uint64_t>(timeout_ms) * 1000000;
    if (TimerTimeout(CLOCK_MONOTONIC, _NTO_TIMEOUT_SEND | _NTO_TIMEOUT_REPLY,
                     nullptr, &timeout, nullptr) == -1) {
        throw system_error("Cannot set IPC timeout");
    }
    if (MsgSend(connection_, message.data(), message.size(),
                reply.data(), reply.size()) == -1) {
        throw system_error("IPC request failed");
    }
    Header header{};
    std::memcpy(&header, reply.data(), sizeof(header));
    if (header.length > MAX_PAYLOAD) {
        throw std::runtime_error("Invalid IPC reply length");
    }
    auto response = decode(reply.data(), sizeof(header) + header.length);
    if (!response.is_object() || !response.value("ok", false)) {
        throw IpcRemoteError(response.value("error", "Invalid IPC reply"));
    }
    return response;
}

IpcServer::IpcServer(const char* service)
{
    attachment_ = name_attach(nullptr, service, 0);
    if (!attachment_) {
        throw system_error(std::string("Cannot attach ") + service);
    }
}

IpcServer::~IpcServer()
{
    if (attachment_) {
        name_detach(attachment_, 0);
    }
}

void IpcServer::serve(const std::atomic<bool>& running, const Handler& handler,
                      const Disconnect& disconnect)
{
    struct Pending {
        rcvid_t rcvid;
        int scoid;
        std::vector<char> data;
    };

    std::atomic<bool> healthy{true};
    std::exception_ptr failure;
    std::mutex mutex;
    std::condition_variable changed;
    std::deque<Pending> pending;
    const auto record_failure = [&] {
        std::lock_guard<std::mutex> lock(mutex);
        if (!failure) {
            failure = std::current_exception();
        }
        healthy.store(false);
        changed.notify_all();
    };
    const auto process_requests = [&] {
        try {
            while (true) {
                Pending message;
                {
                    std::unique_lock<std::mutex> lock(mutex);
                    changed.wait(lock, [&] {
                        return !running.load() || !healthy.load() || !pending.empty();
                    });
                    if (!running.load() || !healthy.load()) {
                        break;
                    }
                    message = std::move(pending.front());
                    pending.pop_front();
                }
                _msg_info current{};
                if (MsgInfo(message.rcvid, &current) == -1) {
                    continue;
                }
                json response;
                try {
                    _client_info client{};
                    if (ConnectClientInfo(message.scoid, &client, 0) == -1) {
                        throw system_error("Cannot identify IPC client");
                    }
                    auto request = decode(message.data.data(), message.data.size());
                    response = handler(request, client.cred.euid, message.scoid);
                    response["ok"] = true;
                } catch (const std::exception& error) {
                    response = {{"ok", false}, {"error", error.what()}};
                }
                auto reply = encode(response);
                if (MsgReply(message.rcvid, EOK, reply.data(), reply.size()) == -1 &&
                    errno != ESRCH) {
                    throw system_error("IPC reply failed");
                }
            }
        } catch (...) {
            record_failure();
        }
    };

    std::vector<std::thread> request_workers;
    try {
        request_workers.emplace_back(process_requests);
        request_workers.emplace_back(process_requests);
        std::vector<char> buffer(sizeof(Header) + MAX_PAYLOAD);
        while (running.load() && healthy.load()) {
            _msg_info info{};
            const std::uint64_t timeout = 100000000;
            if (TimerTimeout(CLOCK_MONOTONIC, _NTO_TIMEOUT_RECEIVE,
                             nullptr, &timeout, nullptr) == -1) {
                throw system_error("Cannot set IPC receive timeout");
            }
            const auto rcvid = MsgReceive(attachment_->chid, buffer.data(),
                                          buffer.size(), &info);
            if (rcvid == -1) {
                if (errno == EINTR || errno == ETIMEDOUT) {
                    continue;
                }
                throw system_error("IPC receive failed");
            }
            if (rcvid == 0) {
                _pulse pulse{};
                std::memcpy(&pulse, buffer.data(), sizeof(pulse));
                if (pulse.code == _PULSE_CODE_DISCONNECT) {
                    if (disconnect) {
                        disconnect(pulse.scoid);
                    }
                    ConnectDetach(pulse.scoid);
                } else if (pulse.code == _PULSE_CODE_UNBLOCK) {
                    _msg_info blocked{};
                    if (MsgInfo(pulse.value.sival_long, &blocked) != -1 &&
                        (blocked.flags & _NTO_MI_UNBLOCK_REQ)) {
                        MsgError(pulse.value.sival_long, -1);
                    }
                }
                continue;
            }
            if (info.srcmsglen < 0 ||
                static_cast<std::size_t>(info.srcmsglen) > buffer.size()) {
                MsgError(rcvid, EMSGSIZE);
                continue;
            }
            if (info.srcmsglen >= static_cast<decltype(info.srcmsglen)>(
                    sizeof(std::uint16_t))) {
                std::uint16_t type = 0;
                std::memcpy(&type, buffer.data(), sizeof(type));
                if (type <= _IO_MAX) {
                    MsgError(rcvid, ENOSYS);
                    continue;
                }
            }
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (pending.size() >= 32) {
                    MsgError(rcvid, EAGAIN);
                    continue;
                }
                pending.push_back({rcvid, info.scoid,
                    std::vector<char>(buffer.begin(), buffer.begin() + info.srcmsglen)});
            }
            changed.notify_one();
        }
    } catch (...) {
        record_failure();
    }
    healthy.store(false);
    changed.notify_all();
    for (auto& request_worker : request_workers) {
        request_worker.join();
    }
    for (const auto& message : pending) {
        MsgError(message.rcvid, ECANCELED);
    }
    if (failure) {
        std::rethrow_exception(failure);
    }
}

} // namespace pqx

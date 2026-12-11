#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>

#include "joint.hpp"

namespace pqx {

class ActionQueue {
public:
    void begin(const std::string& task, std::uint64_t epoch,
               std::uint64_t deadline_ns, bool execute)
    {
        if (task.empty() || epoch == 0 || deadline_ns == 0) {
            throw std::runtime_error("Invalid robot session");
        }
        if (task == task_ && stopped_) {
            throw std::runtime_error("Robot session was stopped");
        }
        if (task == task_ && epoch <= epoch_) {
            throw std::runtime_error("Stale robot session");
        }
        if (task == task_ &&
            (deadline_ns != deadline_ns_ || execute != execute_)) {
            throw std::runtime_error("Robot session parameters changed");
        }
        if (task != task_) {
            if (!task_.empty() && !stopped_) {
                throw std::runtime_error("Another robot session is active");
            }
            actions_.clear();
            offset_ = 0;
            sequence_ = 0;
        }
        task_ = task;
        epoch_ = epoch;
        deadline_ns_ = deadline_ns;
        execute_ = execute;
        connected_ = true;
        stopped_ = false;
    }

    void replace(const std::string& task, std::uint64_t epoch,
                 std::uint64_t sequence, const ActionChunk& actions,
                 std::uint64_t now_ns)
    {
        if (task != task_ || epoch != epoch_ || !connected_ || stopped_ ||
            !execute_ || now_ns >= deadline_ns_) {
            throw std::runtime_error("Robot session is not accepting actions");
        }
        if (sequence <= sequence_) {
            throw std::runtime_error("Stale action chunk");
        }
        if (actions.empty()) {
            throw std::runtime_error("Action chunk must not be empty");
        }
        for (const auto& action : actions) {
            for (double value : action) {
                if (!std::isfinite(value)) {
                    throw std::runtime_error("Invalid action value");
                }
            }
        }
        actions_ = actions;
        offset_ = 0;
        sequence_ = sequence;
    }

    std::optional<JointPositions> next(std::uint64_t now_ns)
    {
        if (stopped_ || now_ns >= deadline_ns_) {
            actions_.clear();
            offset_ = 0;
            return std::nullopt;
        }
        if (offset_ == actions_.size()) {
            return std::nullopt;
        }
        return actions_[offset_++];
    }

    void disconnect() { connected_ = false; }

    void stop()
    {
        stopped_ = true;
        connected_ = false;
        actions_.clear();
        offset_ = 0;
    }

    std::size_t remaining() const { return actions_.size() - offset_; }
    bool connected() const { return connected_; }
    bool stopped() const { return stopped_; }
    bool executing() const { return execute_; }
    const std::string& task() const { return task_; }
    std::uint64_t epoch() const { return epoch_; }
    std::uint64_t deadline_ns() const { return deadline_ns_; }

private:
    std::string task_;
    std::uint64_t epoch_ = 0;
    std::uint64_t sequence_ = 0;
    std::uint64_t deadline_ns_ = 0;
    bool connected_ = false;
    bool stopped_ = false;
    bool execute_ = false;
    ActionChunk actions_;
    std::size_t offset_ = 0;
};

} // namespace pqx

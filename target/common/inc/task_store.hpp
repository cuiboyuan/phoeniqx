#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <stdexcept>
#include <string>

#include "nlohmann/json.hpp"

namespace pqx {

class TaskPersistenceError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

class TaskStore {
public:
    explicit TaskStore(const std::string& directory);
    std::optional<nlohmann::json> read() const;
    void start(const nlohmann::json& task, std::uint64_t expected_revision);
    void update(const std::string& task_id,
                const std::function<void(nlohmann::json&)>& change);
    void while_active(const std::string& task_id,
                      const std::function<void()>& operation) const;
    bool stop();

private:
    std::string directory_;
    std::string path_;
    std::string lock_path_;
    std::string start_guard_;
};

std::string boot_marker(const std::string& directory);

} // namespace pqx

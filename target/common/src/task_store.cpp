#include "task_store.hpp"

#include <cerrno>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <limits>
#include <random>
#include <stdexcept>
#include <thread>

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

namespace pqx {
namespace {

using json = nlohmann::json;

std::runtime_error failure(const std::string& operation)
{
    return std::runtime_error(operation + ": " + std::strerror(errno));
}

std::string guard_name(const std::string& directory)
{
    const auto path = std::filesystem::absolute(directory).lexically_normal().string();
    std::uint64_t hash = 14695981039346656037ULL;
    for (unsigned char byte : path) {
        hash = (hash ^ byte) * 1099511628211ULL;
    }
    return "/phoeniqx_start_" + std::to_string(hash);
}

bool start_guard_exists(const std::string& name)
{
    const int fd = shm_open(name.c_str(), O_RDONLY, 0);
    if (fd == -1) {
        if (errno == ENOENT) {
            return false;
        }
        throw failure("Cannot inspect task-start guard");
    }
    if (close(fd) == -1) {
        throw failure("Cannot close task-start guard");
    }
    return true;
}

void create_start_guard(const std::string& name)
{
    const int fd = shm_open(name.c_str(), O_CREAT | O_EXCL | O_RDWR, 0600);
    if (fd == -1) {
        throw TaskPersistenceError(
            std::string("Cannot create task-start guard; stop before retrying: ") +
            std::strerror(errno));
    }
    if (close(fd) == -1) {
        throw TaskPersistenceError(
            std::string("Cannot close task-start guard: ") + std::strerror(errno));
    }
}

void clear_start_guard(const std::string& name)
{
    if (shm_unlink(name.c_str()) == -1 && errno != ENOENT) {
        throw TaskPersistenceError(
            std::string("Cannot clear task-start guard: ") + std::strerror(errno));
    }
}

class FileLock {
public:
    explicit FileLock(const std::string& path)
        : local_lock_(local_mutex_, std::defer_lock)
    {
        if (!local_lock_.try_lock_for(std::chrono::milliseconds(500))) {
            throw std::runtime_error("Timed out locking task state");
        }
        fd_ = open(path.c_str(), O_CREAT | O_RDWR, 0600);
        if (fd_ == -1) {
            throw failure("Cannot open task-state lock");
        }
        struct flock lock{};
        lock.l_type = F_WRLCK;
        lock.l_whence = SEEK_SET;
        const auto deadline = std::chrono::steady_clock::now() +
            std::chrono::milliseconds(500);
        while (fcntl(fd_, F_SETLK, &lock) == -1) {
            if (errno == EINTR) {
                continue;
            }
            if ((errno == EAGAIN || errno == EACCES) &&
                std::chrono::steady_clock::now() < deadline) {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
                continue;
            }
            const auto error = failure("Cannot lock task state");
            close(fd_);
            fd_ = -1;
            throw error;
        }
    }

    ~FileLock() { if (fd_ != -1) close(fd_); }
    FileLock(const FileLock&) = delete;
    FileLock& operator=(const FileLock&) = delete;

private:
    static std::timed_mutex local_mutex_;
    std::unique_lock<std::timed_mutex> local_lock_;
    int fd_ = -1;
};

std::timed_mutex FileLock::local_mutex_;

std::optional<json> read_file(const std::string& path)
{
    std::ifstream input(path);
    if (!input) {
        if (errno == ENOENT) {
            return std::nullopt;
        }
        throw failure("Cannot read task state");
    }
    auto value = json::parse(input);
    if (!value.is_object() || !value.contains("status") ||
        !value.at("status").is_string()) {
        throw std::runtime_error("Invalid task state");
    }
    return value;
}

void write_file(const std::string& directory, const std::string& path,
                const json& value)
{
    const auto temporary = path + ".tmp";
    const auto data = value.dump();
    int fd = open(temporary.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd == -1) {
        throw failure("Cannot create task state");
    }
    std::size_t written = 0;
    while (written < data.size()) {
        const auto count = write(fd, data.data() + written, data.size() - written);
        if (count < 0 && errno == EINTR) {
            continue;
        }
        if (count <= 0) {
            const auto error = failure("Cannot write task state");
            close(fd);
            throw error;
        }
        written += static_cast<std::size_t>(count);
    }
    if (fsync(fd) == -1) {
        const auto error = failure("Cannot synchronize task state");
        close(fd);
        throw error;
    }
    if (close(fd) == -1) {
        throw failure("Cannot close task state");
    }
    if (rename(temporary.c_str(), path.c_str()) == -1) {
        throw failure("Cannot replace task state");
    }
    int dir = open(directory.c_str(), O_RDONLY);
    if (dir == -1) {
        throw failure("Cannot open task-state directory");
    }
    if (fsync(dir) == -1) {
        const auto error = failure("Cannot synchronize task-state directory");
        close(dir);
        throw error;
    }
    close(dir);
}

std::string random_id()
{
    std::random_device random;
    const char* hex = "0123456789abcdef";
    std::string value;
    for (int i = 0; i < 16; ++i) {
        unsigned byte = random() & 255;
        value += hex[byte >> 4];
        value += hex[byte & 15];
    }
    return value;
}

} // namespace

TaskStore::TaskStore(const std::string& directory)
    : directory_(directory),
      path_((std::filesystem::path(directory) / "task.json").string()),
      lock_path_((std::filesystem::path(directory) / "task.lock").string()),
      start_guard_(guard_name(directory))
{
    std::filesystem::create_directories(directory_);
    if (chmod(directory_.c_str(), 0700) == -1) {
        throw failure("Cannot protect task-state directory");
    }
}

std::optional<json> TaskStore::read() const
{
    FileLock lock(lock_path_);
    auto state = read_file(path_);
    if (start_guard_exists(start_guard_)) {
        if (!state) {
            state = json::object();
        }
        (*state)["status"] = "start_unconfirmed";
        (*state)["error"] = "Task start was interrupted; stop before retrying";
    }
    return state;
}

void TaskStore::start(const json& task, std::uint64_t expected_revision)
{
    FileLock lock(lock_path_);
    auto old = read_file(path_);
    const auto revision = old ? old->value("control_revision", std::uint64_t(0)) : 0;
    if (revision != expected_revision ||
        revision == std::numeric_limits<std::uint64_t>::max()) {
        throw std::runtime_error("Task state changed while starting");
    }
    if (old && old->value("status", "") == "active") {
        throw std::runtime_error("A task is already active");
    }
    if (!task.is_object() || task.value("status", "") != "active" ||
        task.value("task_id", "").empty()) {
        throw std::runtime_error("Invalid task state");
    }
    create_start_guard(start_guard_);
    auto next = task;
    next["control_revision"] = revision + 1;
    next["status"] = "starting";
    try {
        write_file(directory_, path_, next);
        next["status"] = "active";
        write_file(directory_, path_, next);
        clear_start_guard(start_guard_);
    } catch (const std::exception& error) {
        const std::string start_error = error.what();
        next["status"] = "failed";
        next["error"] = "Task start could not be persisted";
        try {
            write_file(directory_, path_, next);
        } catch (const std::exception& rollback_error) {
            throw TaskPersistenceError(
                "Task start failed; cancellation persistence unconfirmed: " +
                start_error + "; " + rollback_error.what());
        }
        throw TaskPersistenceError(
            "Task start failed; stop before retrying: " + start_error);
    }
}

void TaskStore::update(const std::string& task_id,
                       const std::function<void(json&)>& change)
{
    FileLock lock(lock_path_);
    auto state = read_file(path_);
    if (start_guard_exists(start_guard_) ||
        !state || state->value("task_id", "") != task_id ||
        state->value("status", "") != "active") {
        throw std::runtime_error("Task is no longer active");
    }
    change(*state);
    write_file(directory_, path_, *state);
}

void TaskStore::while_active(const std::string& task_id,
                             const std::function<void()>& operation) const
{
    FileLock lock(lock_path_);
    auto state = read_file(path_);
    if (start_guard_exists(start_guard_) ||
        !state || state->value("task_id", "") != task_id ||
        state->value("status", "") != "active") {
        throw std::runtime_error("Task is no longer active");
    }
    operation();
}

bool TaskStore::stop()
{
    FileLock lock(lock_path_);
    auto state = read_file(path_);
    const bool active = state && state->value("status", "") == "active";
    if (!state) {
        state = json::object();
    }
    const auto revision = state->value("control_revision", std::uint64_t(0));
    if (revision == std::numeric_limits<std::uint64_t>::max()) {
        throw std::runtime_error("Task control revision exhausted");
    }
    (*state)["control_revision"] = revision + 1;
    (*state)["status"] = "stopped";
    write_file(directory_, path_, *state);
    clear_start_guard(start_guard_);
    return active;
}

std::string boot_marker(const std::string& directory)
{
    FileLock lock((std::filesystem::path(directory) / "boot.lock").string());
    constexpr const char* name = "/phoeniqx_boot";
    int fd = shm_open(name, O_CREAT | O_EXCL | O_RDWR, 0600);
    if (fd >= 0) {
        if (ftruncate(fd, 32) == -1) {
            const auto error = failure("Cannot size boot marker");
            close(fd);
            throw error;
        }
    } else if (errno == EEXIST) {
        fd = shm_open(name, O_RDWR, 0600);
    }
    if (fd == -1) {
        throw failure("Cannot open boot marker");
    }
    struct stat status{};
    if (fstat(fd, &status) == -1) {
        const auto error = failure("Cannot inspect boot marker");
        close(fd);
        throw error;
    }
    if (status.st_size == 0 && ftruncate(fd, 32) == -1) {
        const auto error = failure("Cannot initialize boot marker");
        close(fd);
        throw error;
    }
    if (status.st_size != 0 && status.st_size != 32) {
        close(fd);
        throw std::runtime_error("Invalid boot marker");
    }
    void* memory = mmap(nullptr, 32, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (memory == MAP_FAILED) {
        const auto error = failure("Cannot map boot marker");
        close(fd);
        throw error;
    }
    std::string value(static_cast<const char*>(memory), 32);
    if (value.find_first_not_of("0123456789abcdef") != std::string::npos) {
        const auto id = random_id();
        std::memcpy(memory, id.data(), id.size());
        value = id;
    }
    munmap(memory, 32);
    close(fd);
    return value;
}

} // namespace pqx

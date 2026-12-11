#include "camera.hpp"

#include <camera/camera_api.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <string>
#include <utility>

namespace pqx {

struct Camera::CaptureState {
    using Clock = std::chrono::steady_clock;

    enum class Status {
        Idle,
        Pending,
        Ready,
        Failed
    };

    camera_handle_t handle = CAMERA_HANDLE_INVALID;

    std::mutex mutex;
    std::condition_variable ready;

    unsigned count = 0;
    Status status = Status::Idle;

    Clock::time_point deadline;

    CameraFrame frame;

    static void frame_callback(
        camera_handle_t,
        camera_buffer_t* b,
        void* arg)
    {
        if (!b || !b->framebuf ||
            b->frametype != CAMERA_FRAMETYPE_YCBYCR) {
            return;
        }

        auto& s = *static_cast<CaptureState*>(arg);

        std::lock_guard<std::mutex> lock(s.mutex);

        // Allow auto-exposure to stabilize once.
        if (s.count < 60 && ++s.count < 60) {
            return;
        }

        // Ignore frames unless a capture is requested.
        if (s.status != Status::Pending ||
            Clock::now() >= s.deadline) {
            return;
        }

        const auto& d = b->framedesc.ycbycr;

        if (d.width <= 0 || d.width > 1920 ||
            d.width % 2 ||
            d.height <= 0 || d.height > 1080 ||
            d.stride < d.width * 2) {
            return;
        }

        s.frame.width = d.width;
        s.frame.height = d.height;

        const size_t row =
            static_cast<size_t>(s.frame.width) * 2;

        try {
            s.frame.bytes.resize(row * s.frame.height);

            const auto* data =
                reinterpret_cast<const uint8_t*>(
                    b->framebuf
                );

            // Copy YUYV data without row padding.
            for (int y = 0; y < s.frame.height; ++y) {
                std::memcpy(
                    s.frame.bytes.data() + y * row,
                    data + y * d.stride,
                    row
                );
            }

            if (Clock::now() < s.deadline) {
                s.status = Status::Ready;
            }

        } catch (...) {
            s.status = Status::Failed;
        }

        s.ready.notify_one();
    }
};


Camera::Camera(int id)
    : id_(id),
      state_(std::make_unique<CaptureState>())
{
    auto err = camera_open(
        static_cast<camera_unit_t>(id_),
        CAMERA_MODE_RW,
        &state_->handle
    );

    if (err != CAMERA_EOK) {
        throw std::runtime_error(
            "Camera " + std::to_string(id_) +
            " open failed: " + std::to_string(err)
        );
    }

    err = camera_start_viewfinder(
        state_->handle,
        CaptureState::frame_callback,
        nullptr,
        state_.get()
    );

    if (err != CAMERA_EOK) {
        if (camera_close(state_->handle) != CAMERA_EOK) {
            std::_Exit(1);
        }

        throw std::runtime_error(
            "Camera " + std::to_string(id_) +
            " start failed: " + std::to_string(err)
        );
    }

    std::cout << "Started camera " << id_
              << ", warming up..." << std::endl;
}


Camera::~Camera()
{
    auto stop_err =
        camera_stop_viewfinder(state_->handle);

    auto close_err =
        camera_close(state_->handle);

    if (close_err != CAMERA_EOK) {
        std::cerr << "Camera " << id_
                  << " close failed" << std::endl;

        std::_Exit(1);
    }

    if (stop_err != CAMERA_EOK) {
        std::cerr << "Camera " << id_
                  << " stop failed" << std::endl;
    }
}


void Camera::request_capture()
{
    auto& s = *state_;

    std::lock_guard<std::mutex> lock(s.mutex);

    if (s.status != CaptureState::Status::Idle) {
        throw std::runtime_error(
            "Camera " + std::to_string(id_) +
            " is not ready for a new request"
        );
    }

    s.deadline =
        CaptureState::Clock::now() +
        std::chrono::seconds(15);

    s.status = CaptureState::Status::Pending;
}


CameraFrame Camera::wait_for_frame(const std::function<bool()>& cancelled)
{
    auto& s = *state_;

    std::unique_lock<std::mutex> lock(s.mutex);

    if (s.status == CaptureState::Status::Idle) {
        throw std::runtime_error(
            "Camera " + std::to_string(id_) +
            " has no capture request"
        );
    }

    while (s.status == CaptureState::Status::Pending &&
           CaptureState::Clock::now() < s.deadline &&
           !(cancelled && cancelled())) {
        s.ready.wait_until(lock, std::min(
            s.deadline, CaptureState::Clock::now() +
                std::chrono::milliseconds(50)));
    }

    if (cancelled && cancelled()) {
        s.status = CaptureState::Status::Idle;
        s.frame = CameraFrame{};
        throw std::runtime_error(
            "Camera " + std::to_string(id_) + " capture cancelled"
        );
    }

    const bool received = s.status == CaptureState::Status::Ready ||
                          s.status == CaptureState::Status::Failed;

    if (!received) {
        s.status = CaptureState::Status::Idle;
        s.frame = CameraFrame{};

        throw std::runtime_error(
            "Camera " + std::to_string(id_) +
            " capture timed out"
        );
    }

    if (s.status == CaptureState::Status::Failed) {
        throw std::runtime_error(
            "Camera " + std::to_string(id_) +
            " capture failed"
        );
    }

    CameraFrame frame = std::move(s.frame);

    s.status = CaptureState::Status::Idle;

    lock.unlock();

    std::cout << "Captured camera " << id_
              << ": " << frame.width
              << "x" << frame.height
              << ", " << frame.bytes.size()
              << " bytes" << std::endl;

    return frame;
}

void Camera::cancel_capture()
{
    auto& s = *state_;
    std::lock_guard<std::mutex> lock(s.mutex);
    s.status = CaptureState::Status::Idle;
    s.frame = CameraFrame{};
    s.ready.notify_all();
}

} // namespace pqx
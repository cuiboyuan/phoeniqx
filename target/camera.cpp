#include "camera.hpp"

#include <camera/camera_api.h>

#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <string>
#include <utility>

namespace {

struct CaptureState {
    std::mutex mutex;
    std::condition_variable ready;

    unsigned count = 0;
    bool failed = false;

    CameraFrame frame;
};

void frame_callback(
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

    // Allow auto-exposure to stabilize.
    if (s.failed || !s.frame.bytes.empty() || ++s.count < 60) {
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
            reinterpret_cast<const uint8_t*>(b->framebuf);

        // Copy YUYV data without row padding.
        for (int y = 0; y < s.frame.height; ++y) {
            std::memcpy(
                s.frame.bytes.data() + y * row,
                data + y * d.stride,
                row
            );
        }
    } catch (...) {
        s.failed = true;
    }

    s.ready.notify_one();
}

} // namespace


Camera::Camera(int id)
    : id_(id)
{
}


CameraFrame Camera::capture() const
{
    CaptureState state;

    camera_handle_t handle = CAMERA_HANDLE_INVALID;

    auto err = camera_open(
        static_cast<camera_unit_t>(id_),
        CAMERA_MODE_RW,
        &handle
    );

    if (err != CAMERA_EOK) {
        throw std::runtime_error(
            "Camera " + std::to_string(id_) +
            " open failed: " + std::to_string(err)
        );
    }

    err = camera_start_viewfinder(
        handle,
        frame_callback,
        nullptr,
        &state
    );

    if (err != CAMERA_EOK) {
        if (camera_close(handle) != CAMERA_EOK) {
            std::_Exit(1);
        }

        throw std::runtime_error(
            "Camera " + std::to_string(id_) +
            " start failed: " + std::to_string(err)
        );
    }

    std::cout << "Waiting for camera "
              << id_ << " frame 60...\n";

    bool received;

    {
        std::unique_lock<std::mutex> lock(state.mutex);

        received = state.ready.wait_for(
            lock,
            std::chrono::seconds(15),
            [&] {
                return state.failed ||
                       !state.frame.bytes.empty();
            }
        );
    }

    auto stop_err = camera_stop_viewfinder(handle);
    auto close_err = camera_close(handle);

    if (close_err != CAMERA_EOK) {
        std::cerr << "Camera close failed\n";
        std::_Exit(1);
    }

    if (stop_err != CAMERA_EOK) {
        throw std::runtime_error("Camera stop failed");
    }

    if (!received || state.failed) {
        throw std::runtime_error(
            "Camera " + std::to_string(id_) +
            " capture failed"
        );
    }

    std::cout << "Captured camera " << id_
              << ": " << state.frame.width
              << "x" << state.frame.height
              << ", " << state.frame.bytes.size()
              << " bytes\n";

    return std::move(state.frame);
}
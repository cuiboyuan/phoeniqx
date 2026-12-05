#pragma once

#include <cstdint>
#include <memory>
#include <vector>

namespace pqx {

struct CameraFrame {
    int width = 0;
    int height = 0;

    std::vector<uint8_t> bytes;
};

class Camera {
public:
    explicit Camera(int id);
    ~Camera();

    Camera(const Camera&) = delete;
    Camera& operator=(const Camera&) = delete;

    void request_capture();
    CameraFrame wait_for_frame();

private:
    struct CaptureState;

    int id_;
    std::unique_ptr<CaptureState> state_;
};

} // namespace pqx
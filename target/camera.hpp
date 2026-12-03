#pragma once

#include <cstdint>
#include <vector>

struct CameraFrame {
    int width = 0;
    int height = 0;

    std::vector<uint8_t> bytes;
};

class Camera {
public:
    explicit Camera(int id);

    CameraFrame capture() const;

private:
    int id_;
};
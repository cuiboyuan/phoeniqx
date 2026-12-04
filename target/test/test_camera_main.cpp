#include <camera/camera_api.h>

#include <arpa/inet.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <poll.h>
#include <fcntl.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <iostream>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

struct CameraOrientation {
    int rotation = 0;
    std::string flip = "none";
};

struct Snapshot {
    std::mutex mutex;
    std::condition_variable ready;

    unsigned count = 0;
    int width = 0;
    int height = 0;

    std::vector<uint8_t> bytes;
};

// Camera frame callback
void frame_callback(camera_handle_t,
                    camera_buffer_t* b,
                    void* arg)
{
    if (!b || !b->framebuf ||
        b->frametype != CAMERA_FRAMETYPE_YCBYCR)
        return;

    auto& s = *static_cast<Snapshot*>(arg);
    std::lock_guard<std::mutex> lock(s.mutex);

    // Skip the first 59 frames.
    if (!s.bytes.empty() || ++s.count < 60)
        return;

    const auto& d = b->framedesc.ycbycr;

    if (d.width <= 0 || d.width > 1920 ||
        d.width % 2 ||
        d.height <= 0 || d.height > 1080 ||
        d.stride < d.width * 2)
        return;

    s.width = d.width;
    s.height = d.height;

    const size_t row = static_cast<size_t>(s.width) * 2;

    s.bytes.resize(row * s.height);

    const auto* data =
        reinterpret_cast<const uint8_t*>(b->framebuf);

    // Copy frame data without row padding.
    for (int y = 0; y < s.height; ++y) {
        std::memcpy(
            s.bytes.data() + y * row,
            data + y * d.stride,
            row);
    }

    s.ready.notify_one();
}

// Capture one frame from a camera.
bool capture(int unit, Snapshot& s)
{
    camera_handle_t h = CAMERA_HANDLE_INVALID;

    auto err = camera_open(
        static_cast<camera_unit_t>(unit),
        CAMERA_MODE_RW,
        &h);

    if (err != CAMERA_EOK) {
        std::cerr << "Camera " << unit
                  << " open failed: " << err << '\n';
        return false;
    }

    err = camera_start_viewfinder(
        h, frame_callback, nullptr, &s);

    if (err != CAMERA_EOK) {
        std::cerr << "Camera " << unit
                  << " start failed: " << err << '\n';

        camera_close(h);
        return false;
    }

    std::cout << "Waiting for camera "
              << unit << " frame 60...\n";

    bool ok;

    {
        std::unique_lock<std::mutex> lock(s.mutex);

        ok = s.ready.wait_for(
            lock,
            std::chrono::seconds(15),
            [&] { return !s.bytes.empty(); });
    }

    auto stop_err = camera_stop_viewfinder(h);
    auto close_err = camera_close(h);

    if (stop_err != CAMERA_EOK ||
        close_err != CAMERA_EOK) {

        std::cerr << "Camera cleanup failed\n";

        if (close_err != CAMERA_EOK)
            std::_Exit(1);

        return false;
    }

    if (!ok) {
        std::cerr << "Camera " << unit
                  << ": capture timed out\n";
        return false;
    }

    std::cout << "Captured camera " << unit
              << ": " << s.width
              << "x" << s.height
              << ", " << s.bytes.size()
              << " bytes\n";

    return true;
}

// Connect to Python server with a timeout.
int connect_server(const sockaddr_in& addr)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);

    if (fd < 0)
        return -1;

    int flags = fcntl(fd, F_GETFL, 0);

    if (flags < 0 ||
        fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) {
        close(fd);
        return -1;
    }

    if (connect(
            fd,
            reinterpret_cast<const sockaddr*>(&addr),
            sizeof(addr)) < 0) {

        if (errno != EINPROGRESS) {
            close(fd);
            return -1;
        }

        pollfd p{fd, POLLOUT, 0};
        int error = 0;
        socklen_t len = sizeof(error);

        if (poll(&p, 1, 5000) <= 0 ||
            getsockopt(fd, SOL_SOCKET, SO_ERROR,
                       &error, &len) < 0 ||
            error) {
            close(fd);
            return -1;
        }
    }

    timeval timeout{10, 0};

    if (fcntl(fd, F_SETFL, flags) < 0 ||
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO,
                   &timeout, sizeof(timeout)) < 0 ||
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO,
                   &timeout, sizeof(timeout)) < 0) {
        close(fd);
        return -1;
    }

    return fd;
}

// Ensure all bytes are transmitted.
bool send_all(int fd, const void* data, size_t size)
{
    auto* p = static_cast<const uint8_t*>(data);

    while (size > 0) {
        auto n = send(fd, p, size, 0);

        if (n < 0 && errno == EINTR)
            continue;

        if (n <= 0)
            return false;

        p += n;
        size -= static_cast<size_t>(n);
    }

    return true;
}

// Upload one frame using HTTP POST.
bool upload(const sockaddr_in& addr,
            const char* host,
            int unit,
            const Snapshot& s,
            const CameraOrientation& orientation)
{
    int fd = connect_server(addr);

    if (fd < 0) {
        std::cerr << "Cannot connect to "
                  << host << ":8000\n";
        return false;
    }

    std::ostringstream request;

    request << "POST /camera/" << unit
            << "?width=" << s.width
            << "&height=" << s.height
            << "&rotation=" << orientation.rotation
            << "&flip=" << orientation.flip
            << " HTTP/1.0\r\n"
            << "Host: " << host << ":8000\r\n"
            << "Content-Type: application/octet-stream\r\n"
            << "Content-Length: " << s.bytes.size() << "\r\n"
            << "Connection: close\r\n\r\n";

    const auto header = request.str();

    if (!send_all(fd, header.data(), header.size()) ||
        !send_all(fd, s.bytes.data(), s.bytes.size())) {

        std::cerr << "Upload failed for camera "
                  << unit << '\n';

        close(fd);
        return false;
    }

    // Read HTTP response status.
    std::string status;
    char chunk[512];

    while (status.find('\n') == std::string::npos &&
           status.size() < 4096) {

        auto n = recv(fd, chunk, sizeof(chunk), 0);

        if (n < 0 && errno == EINTR)
            continue;

        if (n <= 0)
            break;

        status.append(chunk, static_cast<size_t>(n));
    }

    close(fd);

    auto newline = status.find('\n');

    if (newline == std::string::npos)
        return false;

    status.resize(newline);

    std::istringstream reply(status);
    std::string version;
    int code = 0;

    reply >> version >> code;

    if (version.rfind("HTTP/", 0) != 0 || code != 200) {
        std::cerr << "Camera " << unit
                  << " rejected: " << status << '\n';
        return false;
    }

    std::cout << "Camera " << unit
              << " saved by server\n";

    return true;
}


int main(int argc, char** argv)
{
    if (argc < 2) {
        std::cerr
            << "Usage: test_camera_snapshot WINDOWS_LAN_IP\n"
            << "  [--overhead-rotation 0|90|180|270]\n"
            << "  [--overhead-flip none|horizontal|vertical|both]\n"
            << "  [--wrist-rotation 0|90|180|270]\n"
            << "  [--wrist-flip none|horizontal|vertical|both]\n";

        return 1;
    }

    CameraOrientation overhead_orientation;
    CameraOrientation wrist_orientation;

    // Parse optional orientation arguments.
    for (int i = 2; i < argc; i += 2) {
        if (i + 1 >= argc) {
            std::cerr << "Missing value for " << argv[i] << '\n';
            return 1;
        }

        std::string option = argv[i];
        std::string value = argv[i + 1];

        if (option == "--overhead-rotation" ||
            option == "--wrist-rotation") {

            if (value != "0" && value != "90" &&
                value != "180" && value != "270") {
                std::cerr << "Invalid rotation: " << value << '\n';
                return 1;
            }

            auto& orientation =
                option == "--overhead-rotation"
                    ? overhead_orientation
                    : wrist_orientation;

            orientation.rotation = std::stoi(value);

        } else if (option == "--overhead-flip" ||
                   option == "--wrist-flip") {

            if (value != "none" &&
                value != "horizontal" &&
                value != "vertical" &&
                value != "both") {
                std::cerr << "Invalid flip: " << value << '\n';
                return 1;
            }

            auto& orientation =
                option == "--overhead-flip"
                    ? overhead_orientation
                    : wrist_orientation;

            orientation.flip = value;

        } else {
            std::cerr << "Unknown option: " << option << '\n';
            return 1;
        }
    }

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(8000);

    if (inet_pton(AF_INET, argv[1], &addr.sin_addr) != 1) {
        std::cerr << "Invalid IPv4 address\n";
        return 1;
    }

    std::signal(SIGPIPE, SIG_IGN);

    Snapshot top;
    Snapshot wrist;

    // Capture both cameras.
    if (!capture(5, top) || !capture(8, wrist))
        return 1;

    // Send raw frames and orientation metadata to WSL.
    if (!upload(addr, argv[1], 5, top, overhead_orientation) ||
        !upload(addr, argv[1], 8, wrist, wrist_orientation))
        return 1;

    std::cout << "Both snapshots saved on WSL. Done.\n";

    return 0;
}

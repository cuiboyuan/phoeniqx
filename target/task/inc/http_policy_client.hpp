#pragma once

#include <curl/curl.h>

#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>
#include <random>
#include <string>
#include <utility>
#include <vector>
#include <stdexcept>
#include <iostream>

#include "camera.hpp"
#include "joint.hpp"
#include "nlohmann/json.hpp"

namespace pqx {

using json = nlohmann::json;
struct CameraOrientation {
    int rotation = 0;
    std::string flip = "none";
};

class PolicyClient {
public:
    PolicyClient(const std::string& ip, int port, long timeout_seconds = 60,
                 const std::string& backup_ip = "", int backup_port = 8001,
                 const std::string& run_id = "",
                 std::function<bool()> cancelled = {})
        : url_(
            "http://" + ip + ":" +
            std::to_string(port) + "/infer"
        ),
          health_url_(
            "http://" + ip + ":" +
            std::to_string(port) + "/health"
        ),
          backup_url_(backup_ip.empty() ? "" :
            "http://" + backup_ip + ":" +
            std::to_string(backup_port) + "/infer"),
          timeout_seconds_(timeout_seconds),
          run_id_(run_id.empty() ? make_run_id() : run_id),
          cancelled_(std::move(cancelled))
    {
        if (timeout_seconds_ <= 0) {
            throw std::invalid_argument("Inference timeout must be positive");
        }

        curl_ = curl_easy_init();

        if (!curl_) {
            throw std::runtime_error("curl initialization failed");
        }
    }

    ~PolicyClient()
    {
        curl_easy_cleanup(curl_);
    }

    PolicyClient(const PolicyClient&) = delete;
    PolicyClient& operator=(const PolicyClient&) = delete;

    void check_primary()
    {
        std::string response;
        curl_easy_reset(curl_);
        curl_easy_setopt(curl_, CURLOPT_URL, health_url_.c_str());
        curl_easy_setopt(curl_, CURLOPT_WRITEFUNCTION, &write_callback);
        curl_easy_setopt(curl_, CURLOPT_WRITEDATA, &response);
        curl_easy_setopt(curl_, CURLOPT_CONNECTTIMEOUT_MS, 1000L);
        curl_easy_setopt(curl_, CURLOPT_TIMEOUT_MS, 1000L);
        curl_easy_setopt(curl_, CURLOPT_NOSIGNAL, 1L);
        curl_easy_setopt(curl_, CURLOPT_NOPROGRESS, 0L);
        curl_easy_setopt(curl_, CURLOPT_XFERINFOFUNCTION, &progress_callback);
        curl_easy_setopt(curl_, CURLOPT_XFERINFODATA, this);

        const auto result = curl_easy_perform(curl_);
        if (result != CURLE_OK) {
            throw std::runtime_error(curl_easy_strerror(result));
        }
        long status = 0;
        curl_easy_getinfo(curl_, CURLINFO_RESPONSE_CODE, &status);
        if (status != 200) {
            throw std::runtime_error("Primary health check returned HTTP " +
                                     std::to_string(status));
        }
        if (json::parse(response).value("status", "") != "ready") {
            throw std::runtime_error("Primary policy is not ready");
        }
    }

    ActionChunk infer(
        uint64_t observation_id,
        const JointPositions& positions,
        const json& calibration,
        const std::string& task,
        const CameraFrame& overhead,
        const CameraFrame& wrist,
        const CameraOrientation& overhead_orientation = {},
        const CameraOrientation& wrist_orientation = {})
    {
        try {
            return infer_from(
                url_, observation_id, positions, calibration, task, overhead,
                wrist, overhead_orientation, wrist_orientation
            );
        } catch (const std::exception& error) {
            if (backup_url_.empty()) {
                throw;
            }
            std::cerr << "Primary policy inference failed: " << error.what()
                      << "; trying backup policy." << std::endl;
        }

        return infer_from(
            backup_url_, observation_id, positions, calibration, task, overhead,
            wrist, overhead_orientation, wrist_orientation
        );
    }

    ActionChunk infer_selected(
        bool backup,
        uint64_t observation_id,
        const JointPositions& positions,
        const json& calibration,
        const std::string& task,
        const CameraFrame& overhead,
        const CameraFrame& wrist,
        const CameraOrientation& overhead_orientation = {},
        const CameraOrientation& wrist_orientation = {})
    {
        const auto& url = backup ? backup_url_ : url_;
        if (url.empty()) {
            throw std::runtime_error("Backup policy is not configured");
        }
        return infer_from(url, observation_id, positions, calibration, task,
                          overhead, wrist, overhead_orientation, wrist_orientation);
    }

    static std::string make_run_id()
    {
        std::random_device random;
        std::uniform_int_distribution<int> byte(0, 255);
        const char* hex = "0123456789abcdef";
        std::string id;
        id.reserve(32);

        for (int i = 0; i < 16; ++i) {
            int value = byte(random);
            id += hex[value >> 4];
            id += hex[value & 15];
        }

        return id;
    }

private:
    ActionChunk infer_from(
        const std::string& url,
        uint64_t observation_id,
        const JointPositions& positions,
        const json& calibration,
        const std::string& task,
        const CameraFrame& overhead,
        const CameraFrame& wrist,
        const CameraOrientation& overhead_orientation,
        const CameraOrientation& wrist_orientation)
    {
        json metadata = {
            {"run_id", run_id_},
            {"observation_id", observation_id},
            {"joint_positions", positions},
            {"calibration", calibration},
            {"task", task},
            {"image_format", "yuyv"},

            {"overhead", {
                {"width", overhead.width},
                {"height", overhead.height},
                {"rotation", overhead_orientation.rotation},
                {"flip", overhead_orientation.flip}
            }},

            {"wrist", {
                {"width", wrist.width},
                {"height", wrist.height},
                {"rotation", wrist_orientation.rotation},
                {"flip", wrist_orientation.flip}
            }}
        };

        std::string metadata_str = metadata.dump();
        std::string response;

        curl_easy_reset(curl_);

        using MimePtr = std::unique_ptr<
            curl_mime, decltype(&curl_mime_free)
        >;

        MimePtr mime(
            curl_mime_init(curl_),
            curl_mime_free
        );

        if (!mime) {
            throw std::runtime_error("MIME initialization failed");
        }

        // Robot state and task.
        auto* part = curl_mime_addpart(mime.get());

        curl_mime_name(part, "metadata");
        curl_mime_data(
            part,
            metadata_str.c_str(),
            metadata_str.size()
        );

        // Camera observations.
        add_image(mime.get(), "overhead", overhead);
        add_image(mime.get(), "wrist", wrist);

        curl_easy_setopt(curl_, CURLOPT_URL, url.c_str());
        curl_easy_setopt(curl_, CURLOPT_MIMEPOST, mime.get());

        curl_easy_setopt(
            curl_, CURLOPT_WRITEFUNCTION, &write_callback
        );

        curl_easy_setopt(curl_, CURLOPT_WRITEDATA, &response);
        curl_easy_setopt(curl_, CURLOPT_CONNECTTIMEOUT_MS, 3000L);
        curl_easy_setopt(curl_, CURLOPT_TIMEOUT, timeout_seconds_);
        curl_easy_setopt(curl_, CURLOPT_NOSIGNAL, 1L);
        curl_easy_setopt(curl_, CURLOPT_NOPROGRESS, 0L);
        curl_easy_setopt(curl_, CURLOPT_XFERINFOFUNCTION, &progress_callback);
        curl_easy_setopt(curl_, CURLOPT_XFERINFODATA, this);

        // Send request synchronously
        CURLcode result = curl_easy_perform(curl_);

        long status = 0;
        curl_easy_getinfo(
            curl_, CURLINFO_RESPONSE_CODE, &status
        );

        curl_easy_setopt(
            curl_, CURLOPT_MIMEPOST,
            static_cast<curl_mime*>(nullptr)
        );

        if (result != CURLE_OK) {
            throw std::runtime_error(
                curl_easy_strerror(result)
            );
        }

        if (status != 200) {
            throw std::runtime_error(
                "HTTP " + std::to_string(status) +
                ": " + response
            );
        }

        json body = json::parse(response);

        if (body.at("observation_id").get<uint64_t>()
                != observation_id) {

            throw std::runtime_error("Observation ID mismatch");
        }

        const auto& action_data = body.at("actions");

        if (!action_data.is_array() || action_data.empty()) {
            throw std::runtime_error("Invalid action chunk");
        }

        ActionChunk actions;

        for (const auto& action : action_data) {
            if (!action.is_array() || action.size() != 6) {
                throw std::runtime_error("Invalid action shape");
            }

            auto positions = action.get<JointPositions>();

            for (double position : positions) {
                if (!std::isfinite(position)) {
                    throw std::runtime_error("Invalid action value");
                }
            }

            actions.push_back(positions);
        }

        return actions;
    }

    CURL* curl_;
    std::string url_;
    std::string health_url_;
    std::string backup_url_;
    long timeout_seconds_;
    const std::string run_id_;
    std::function<bool()> cancelled_;

    static int progress_callback(void* context, curl_off_t, curl_off_t,
                                 curl_off_t, curl_off_t)
    {
        const auto& self = *static_cast<PolicyClient*>(context);
        try {
            return self.cancelled_ && self.cancelled_() ? 1 : 0;
        } catch (const std::exception& error) {
            std::cerr << "Inference cancellation check failed: " << error.what() << std::endl;
            return 1;
        }
    }

    static void add_image(
    curl_mime* mime,
    const std::string& name,
    const CameraFrame& image)
    {
        auto* part = curl_mime_addpart(mime);

        if (!part) {
            throw std::runtime_error(
                "Failed to create image MIME part"
            );
        }

        curl_mime_name(part, name.c_str());

        curl_mime_filename(
            part,
            (name + ".yuyv").c_str()
        );

        curl_mime_type(
            part,
            "application/octet-stream"
        );

        curl_mime_data(
            part,
            reinterpret_cast<const char*>(
                image.bytes.data()
            ),
            image.bytes.size()
        );
    }

    static size_t write_callback(
        char* data,
        size_t size,
        size_t count,
        void* context)
    {
        auto* response = static_cast<std::string*>(context);

        const auto length = size * count;

        response->append(data, length);

        return length;
    }
};
} // namespace pqx
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "camera.h"
#include "video_frame.h"
#include <chrono>
#include <condition_variable>
#include <deque>
#include <limits>
#include <mutex>

namespace ols {
    struct PhotoMetadata {
        std::string camera;
        int bin = 1;
        double exposure_ms = std::numeric_limits<double>::quiet_NaN();
        double gain = std::numeric_limits<double>::quiet_NaN();
        double offset = std::numeric_limits<double>::quiet_NaN();
        CamSensorInfo sensor;
        double temperature = std::numeric_limits<double>::quiet_NaN();
    };

    struct PhotoFrame {
        CamStreamType format;
        CamBayerType bayer;
        int width, height;
        int counter;
        double timestamp;
        std::shared_ptr<VideoFrame> pixels;
        PhotoMetadata metadata;
    };

    struct PhotoOptions {
        bool stretch = false;
        int rotation = 0; // clockwise degrees
        bool mirror = false; // horizontal flip after rotation
    };

    enum PhotoOutput { photo_png = 1, photo_jpeg = 2, photo_tiff = 4, photo_fits = 8,
                       photo_thumbnail = 16 };

    bool photo_has_sensor_samples(CamStreamType format);
    void write_photo(PhotoFrame const &frame, PhotoOptions options, PhotoOutput output,
                     std::string const &path);

    class PhotoCapture {
        struct Request;
    public:
        using Ticket = std::shared_ptr<Request>;

        void start();
        void stop(std::string const &reason);
        void frame_error(std::string const &reason);
        Ticket request(PhotoMetadata metadata);
        PhotoFrame take(Ticket const &ticket);
        std::shared_ptr<VideoFrame> offer(CamFrame const &frame);

    private:
        void fail_pending(std::string const &reason);

        struct Request {
            PhotoMetadata metadata;
            std::chrono::steady_clock::time_point deadline;
            std::unique_ptr<PhotoFrame> frame;
            std::string error;
        };

        std::mutex mutex_;
        std::condition_variable ready_;
        std::deque<Ticket> pending_;
        bool active_ = false;
    };
}

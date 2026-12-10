// SPDX-License-Identifier: GPL-3.0-or-later
#include <cstring>
#include <cstdlib>
#include <algorithm>
#include <cmath>
#include <fstream>
#include "photography.h"
#include "live_stretch.h"
#include "tiffmat.h"
#ifdef WITH_CFITSIO
#include "fitsmat.h"
#endif
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>

namespace ols {
namespace {
    int pixel_type(CamStreamType format)
    {
        switch(format) {
        case stream_mono8: case stream_raw8: return CV_8UC1;
        case stream_mono16: case stream_raw16: return CV_16UC1;
        case stream_rgb24: return CV_8UC3;
        case stream_rgb48: return CV_16UC3;
        case stream_yuv2: return CV_8UC2;
        default: return -1;
        }
    }

    bool complete(CamFrame const &frame)
    {
        if(!frame.data || frame.width <= 0 || frame.height <= 0)
            return false;
        int type = pixel_type(frame.format);
        if(type >= 0) {
            size_t row_bytes = size_t(frame.width) * CV_ELEM_SIZE(type);
            return frame.data_size / row_bytes == size_t(frame.height)
                && frame.data_size % row_bytes == 0;
        }
        if(frame.format != stream_mjpeg || frame.data_size < 4
           || frame.data_size > size_t(std::numeric_limits<int>::max()))
            return false;
        auto bytes = static_cast<unsigned char const *>(frame.data);
        size_t end = frame.data_size;
        while(end > 2 && bytes[end - 1] == 0)
            --end;
        return end >= 4 && bytes[0] == 0xff && bytes[1] == 0xd8
            && bytes[end - 2] == 0xff && bytes[end - 1] == 0xd9;
    }

    cv::Mat photo_pixels(PhotoFrame const &frame)
    {
        if(frame.format == stream_mjpeg) {
            cv::Mat jpeg(1, int(frame.pixels->size()), CV_8UC1, frame.pixels->data());
            auto decoded = cv::imdecode(jpeg, cv::IMREAD_UNCHANGED);
            if(decoded.empty() || decoded.cols != frame.width || decoded.rows != frame.height)
                throw CamError("Camera returned an invalid JPEG frame");
            return decoded;
        }
        return cv::Mat(frame.height, frame.width, pixel_type(frame.format), frame.pixels->data());
    }

    cv::Mat conventional(PhotoFrame const &frame, cv::Mat image, PhotoOptions options,
                         PhotoOutput output)
    {
        if(frame.format == stream_yuv2) {
            cv::Mat color;
            cv::cvtColor(image, color, cv::COLOR_YUV2BGR_YUYV);
            image = color;
        }
        if(frame.format == stream_raw8 || frame.format == stream_raw16) {
            int conversion = -1;
            switch(frame.bayer) {
            case bayer_rg: conversion = cv::COLOR_BayerBG2BGR; break;
            case bayer_gr: conversion = cv::COLOR_BayerGB2BGR; break;
            case bayer_bg: conversion = cv::COLOR_BayerRG2BGR; break;
            case bayer_gb: conversion = cv::COLOR_BayerGR2BGR; break;
            case bayer_na: break;
            }
            if(conversion != -1) {
                cv::Mat color;
                cv::cvtColor(image, color, conversion);
                image = color;
            }
        }
        if(output == photo_thumbnail && std::max(image.cols, image.rows) > 192) {
            cv::Mat small;
            double scale = 192.0 / std::max(image.cols, image.rows);
            cv::resize(image, small, cv::Size(std::max(1, int(image.cols * scale)),
                                             std::max(1, int(image.rows * scale))), 0, 0, cv::INTER_AREA);
            image = small;
        }
        // Keep transformations out of the borrowed sensor buffer.
        if(options.stretch) {
            cv::Mat stretched;
            live_stretch(image, stretched);
            image = stretched;
        }
        else if(output != photo_png && image.depth() == CV_16U) {
            cv::Mat eight_bit;
            image.convertTo(eight_bit, CV_8U, 255.0 / 65535.0);
            image = eight_bit;
        }
        if(options.rotation != 0) {
            cv::Mat rotated;
            int direction = options.rotation == 90 ? cv::ROTATE_90_CLOCKWISE :
                            options.rotation == 180 ? cv::ROTATE_180 : cv::ROTATE_90_COUNTERCLOCKWISE;
            cv::rotate(image, rotated, direction);
            image = rotated;
        }
        if(options.mirror) {
            cv::Mat flipped;
            cv::flip(image, flipped, 1);
            image = flipped;
        }
        return image;
    }
}

bool photo_has_sensor_samples(CamStreamType format)
{
    return pixel_type(format) >= 0 && format != stream_yuv2;
}

void PhotoCapture::start()
{
    std::lock_guard<std::mutex> lock(mutex_);
    fail_pending("Camera stream changed");
    active_ = true;
}

void PhotoCapture::stop(std::string const &reason)
{
    std::lock_guard<std::mutex> lock(mutex_);
    active_ = false;
    fail_pending(reason);
}

void PhotoCapture::frame_error(std::string const &reason)
{
    std::lock_guard<std::mutex> lock(mutex_);
    fail_pending(reason);
}

void PhotoCapture::fail_pending(std::string const &reason)
{
    for(auto const &ticket : pending_)
        ticket->error = reason;
    pending_.clear();
    ready_.notify_all();
}

PhotoCapture::Ticket PhotoCapture::request(PhotoMetadata metadata)
{
    std::lock_guard<std::mutex> lock(mutex_);
    if(!active_)
        throw CamError("Start the live preview before taking a photograph");
    if(pending_.size() >= 3)
        throw CamError("Shutter is busy. Try again when a photograph finishes.");
    auto ticket = std::make_shared<Request>();
    double exposure = std::isfinite(metadata.exposure_ms) ? metadata.exposure_ms : 0;
    // Allow an exposure already in progress plus one complete frame per request.
    auto wait_ms = static_cast<long long>(std::max(0.0, std::min(exposure, 86400000.0)) * 4 + 15000);
    ticket->deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(wait_ms);
    ticket->metadata = std::move(metadata);
    pending_.push_back(ticket);
    return ticket;
}

PhotoFrame PhotoCapture::take(Ticket const &ticket)
{
    std::unique_lock<std::mutex> lock(mutex_);
    if(!ready_.wait_until(lock, ticket->deadline, [&] { return ticket->frame || !ticket->error.empty(); })) {
        auto found = std::find(pending_.begin(), pending_.end(), ticket);
        if(found != pending_.end())
            pending_.erase(found);
        throw CamError("No complete frame received. Check the camera connection.");
    }
    if(!ticket->error.empty())
        throw CamError(ticket->error);
    return *ticket->frame;
}

std::shared_ptr<VideoFrame> PhotoCapture::offer(CamFrame const &frame)
{
    std::lock_guard<std::mutex> lock(mutex_);
    while(!pending_.empty() && std::chrono::steady_clock::now() >= pending_.front()->deadline) {
        pending_.front()->error = "No complete frame received. Check the camera connection.";
        pending_.pop_front();
        ready_.notify_all();
    }
    if(pending_.empty() || !complete(frame))
        return {};

    auto ticket = pending_.front();
    pending_.pop_front();
    std::shared_ptr<VideoFrame> pixels;
    try {
        pixels = std::make_shared<VideoFrame>(frame.data, frame.data_size);
        ticket->frame.reset(new PhotoFrame{frame.format, frame.bayer, frame.width, frame.height,
                                           frame.frame_counter, frame.unix_timestamp, pixels,
                                           std::move(ticket->metadata)});
    }
    catch(std::bad_alloc const &) {
        ticket->error = "Insufficient memory to copy the camera frame";
    }
    ready_.notify_all();
    return pixels;
}

void write_photo(PhotoFrame const &frame, PhotoOptions options, PhotoOutput output,
                 std::string const &path)
{
    if(output == photo_tiff || output == photo_fits) {
        if(!photo_has_sensor_samples(frame.format))
            throw CamError("Select a Mono, RAW, or RGB stream for scientific output");
        cv::Mat image = photo_pixels(frame);
        bool bayer = frame.format == stream_raw8 || frame.format == stream_raw16;
        auto pattern = bayer ? frame.bayer : bayer_na;
        if(output == photo_tiff) {
            if(image.depth() == CV_8U) {
                cv::Mat promoted;
                image.convertTo(promoted, CV_16U);
                image = promoted;
            }
            save_tiff(image, path, true, pattern);
            return;
        }
#ifdef WITH_CFITSIO
        save_photo_fits(image, path, frame, pattern);
        return;
#else
        throw CamError("This build does not include FITS support");
#endif
    }

    cv::Mat image = conventional(frame, photo_pixels(frame), options, output);
    std::vector<unsigned char> bytes;
    if(!cv::imencode(output == photo_png ? ".png" : ".jpg", image, bytes))
        throw CamError("Image encoder failed");
    std::ofstream file(path, std::ios::binary);
    file.write(reinterpret_cast<char const *>(bytes.data()), bytes.size());
    file.close();
    if(!file)
        throw CamError("Could not write photograph data");
}
}

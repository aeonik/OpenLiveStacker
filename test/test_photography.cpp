// SPDX-License-Identifier: GPL-3.0-or-later
#include "photography.h"
#include "ols.h"
#include "plate_solver.h"
#include "tiffmat.h"
#include <opencv2/imgcodecs.hpp>
#include <tiffio.h>
#ifdef WITH_CFITSIO
#include <fitsio.h>
#endif
#include <algorithm>
#include <atomic>
#include <future>
#include <iostream>
#include <iterator>
#include <filesystem>
#include <fstream>

namespace {
using namespace ols;

void check(bool ok, char const *message)
{
    if(!ok)
        throw std::runtime_error(message);
}

template<class Fn> void expect_error(Fn fn, std::string const &message)
{
    try {
        fn();
    }
    catch(std::exception const &e) {
        check(std::string(e.what()).find(message) != std::string::npos, e.what());
        return;
    }
    throw std::runtime_error("Expected an error: " + message);
}

CamFrame sensor_frame(uint16_t *samples, int counter, CamStreamType format = stream_mono16)
{
    CamFrame frame{};
    frame.format = format;
    frame.width = 6;
    frame.height = 4;
    frame.frame_counter = counter;
    frame.unix_timestamp = 1760000000.125;
    frame.data = samples;
    frame.data_size = 24 * sizeof(*samples);
    return frame;
}

void capture_test()
{
    PhotoCapture capture;
    expect_error([&] { capture.request({}); }, "Start the live preview");
    capture.start();
    uint16_t borrowed[24]{};
    check(!capture.offer(sensor_frame(borrowed, 0)), "Copied a frame without a shutter request");
    auto first = capture.request({});
    auto second = capture.request({});
    auto third = capture.request({});
    expect_error([&] { capture.request({}); }, "busy");

    auto truncated = sensor_frame(borrowed, 1);
    truncated.data_size--;
    check(!capture.offer(truncated), "Accepted a partial frame");

    auto waiting = std::async(std::launch::async, [&] { return capture.take(first); });
    check(waiting.wait_for(std::chrono::milliseconds(20)) == std::future_status::timeout,
          "Partial frame completed the shutter request");
    auto preview = std::async(std::launch::async, [&] {
        int delivered = 0;
        for(int counter = 2; counter < 40; counter++) {
            borrowed[0] = 60000 + counter;
            auto incoming = sensor_frame(borrowed, counter);
            auto captured = capture.offer(incoming);
            if(captured)
                check(captured->size() == incoming.data_size, "Preview copy has the wrong size");
            delivered++;
        }
        std::fill(std::begin(borrowed), std::end(borrowed), 0);
        return delivered;
    });
    auto image = waiting.get();
    check(preview.get() == 38, "Repeated captures stalled the streaming producer");
    check(image.counter == 2, "Shutter did not select the first complete frame");
    check(static_cast<uint16_t const *>(image.pixels->data())[0] == 60002, "Camera buffer was reused");
    check(capture.take(second).counter == 3 && capture.take(third).counter == 4,
          "Repeated shutter requests reused or reordered frames");

    auto disconnected = capture.request({});
    capture.stop("USB camera disconnected");
    expect_error([&] { capture.take(disconnected); }, "disconnected");
    capture.start();
    auto capture_error = capture.request({});
    capture.frame_error("Camera timed out");
    expect_error([&] { capture.take(capture_error); }, "timed out");
    auto recovered = capture.request({});
    capture.offer(sensor_frame(borrowed, 41));
    check(capture.take(recovered).counter == 41, "Capture failed after a recoverable stream error");
}

void resolution_test(std::filesystem::path const &out, char const *driver_dir)
{
    cv::Mat sensor(24, 36, CV_16UC1);
    for(int y = 0; y < sensor.rows; y++)
        for(int x = 0; x < sensor.cols; x++)
            sensor.at<uint16_t>(y, x) = 4096 + 64 * y + x;
    save_tiff(sensor, (out / "frame_00000001.tiff").string());
    std::ofstream(out / "log.txt") << "1,1760000000.125\n";
    std::ofstream(out / "info.json") << "{\"bayer\":\"RGGB\"}\n";
    CameraDriver::load_driver("sim", driver_dir, out.string().c_str(), "", 0);
    PlateSolver::init((out / "db").string(), "");
    OpenLiveStacker stacker((out / "data").string());
    stacker.init("sim");
    stacker.open_camera(0);
    try {
        CamErrorCode error;
        auto formats = stacker.cam().formats(error);
        error.check();
        check(formats.size() == 2, "Simulation did not expose both resolutions");
        auto full = formats.front();
        auto preview = formats.back();
        std::ostringstream full_id, preview_id;
        full_id << full;
        preview_id << preview;
        stacker.cam().set_parameter(opt_exp, 10, error);
        error.check();
        stacker.start_stream(preview, 10);

        std::string preview_error;
        auto capture = [&](std::string const &id) {
            auto ticket = stacker.request_photo(id, true, preview_error);
            check(preview_error.empty(), "Preview restart failed");
            return stacker.photography()->take(ticket);
        };
        auto cropped = capture(preview_id.str());
        check(cropped.width == 12 && cropped.height == 8 && cropped.bayer == bayer_rg,
              "Preview capture dimensions or Bayer phase changed");
        auto cropped_samples = static_cast<uint16_t const *>(cropped.pixels->data());
        check(cropped_samples[0] == sensor.at<uint16_t>(8, 12), "Preview crop is not centered");

        expect_error([&] { capture("unknown format"); }, "resolution is unavailable");
        auto first = capture(full_id.str());
        auto second = capture(full_id.str());
        check(first.counter > cropped.counter && second.counter > first.counter, "Shutter reused a prior frame");
        check(first.width == sensor.cols && first.height == sensor.rows && first.format == stream_raw16
              && first.bayer == bayer_rg && first.metadata.exposure_ms == 10 && first.metadata.bin == 1,
              "Switched capture used the wrong dimensions or metadata");
        auto samples = static_cast<uint16_t const *>(first.pixels->data());
        check(std::equal(samples, samples + sensor.total(), sensor.ptr<uint16_t>()),
              "Full-frame capture altered sensor samples");
        auto restored = capture(preview_id.str());
        check(stacker.status() == CameraInterface::cam_streaming && stacker.stream_format().width == preview.width
              && restored.width == preview.width && restored.height == preview.height && restored.counter > second.counter,
              "Preview did not resume at the original resolution");
    }
    catch(...) {
        stacker.close_camera();
        throw;
    }
    stacker.close_camera();
}

void encoding_test(std::filesystem::path const &out)
{
    uint16_t values[] = {0, 1, 255, 256, 4095, 32767, 32768, 50000, 65534, 65535, 6155, 2,
                         18, 45, 258, 3687, 4865, 9763, 65500, 98, 56565, 42, 30112, 309};
    PhotoCapture capture;
    capture.start();
    PhotoMetadata metadata;
    metadata.camera = "Synthetic camera";
    metadata.bin = 2;
    metadata.exposure_ms = 123.5;
    metadata.gain = 120;
    metadata.temperature = -10.25;
    auto request = capture.request(metadata);
    auto incoming = sensor_frame(values, 27);
    capture.offer(incoming);
    auto mono = capture.take(request);
    auto direct_png = (out / "mono.png").string();
    write_photo(mono, {}, photo_png, direct_png);
    auto png = cv::imread(direct_png, cv::IMREAD_UNCHANGED);
    check(png.type() == CV_16UC1 && png.cols == 6 && png.rows == 4, "PNG lost dimensions or depth");
    check(std::equal(std::begin(values), std::end(values), png.ptr<uint16_t>()), "PNG changed samples");

    PhotoOptions options;
    options.rotation = 90;
    options.stretch = true;
    options.mirror = true;
    auto oriented_png = (out / "oriented.png").string();
    write_photo(mono, options, photo_png, oriented_png);
    auto oriented = cv::imread(oriented_png, cv::IMREAD_UNCHANGED);
    check(oriented.type() == CV_8UC1 && oriented.cols == 4 && oriented.rows == 6, "Preview settings not applied");
    auto jpeg_path = (out / "mono.jpg").string();
    write_photo(mono, {}, photo_jpeg, jpeg_path);
    check(cv::imread(jpeg_path, cv::IMREAD_UNCHANGED).type() == CV_8UC1, "Invalid JPEG output");
    expect_error([&] { write_photo(mono, {}, photo_png, (out / "missing" / "file.png").string()); }, "write photograph");

    auto mono_path = (out / "mono.tiff").string();
    write_photo(mono, options, photo_tiff, mono_path);
    auto tiff = load_tiff(mono_path);
    check(tiff.type() == CV_16UC1 && tiff.cols == 6 && tiff.rows == 4, "Raw TIFF inherited display options");
    check(std::equal(std::begin(values), std::end(values), tiff.ptr<uint16_t>()), "TIFF changed raw values");

    auto bayer = mono;
    bayer.format = stream_raw16;
    bayer.bayer = bayer_gr;
    auto bayer_path = (out / "bayer.tiff").string();
    write_photo(bayer, options, photo_tiff, bayer_path);
    TIFF *mosaic = TIFFOpen(bayer_path.c_str(), "r");
    check(mosaic != nullptr, "Could not read TIFF");
    uint16_t interpretation = 0, count = 0;
    uint16_t *dims = nullptr;
    uint8_t *pattern = nullptr;
    bool tagged = TIFFGetField(mosaic, TIFFTAG_PHOTOMETRIC, &interpretation)
        && TIFFGetField(mosaic, TIFFTAG_CFAREPEATPATTERNDIM, &dims)
        && TIFFGetField(mosaic, TIFFTAG_CFAPATTERN, &count, &pattern)
        && interpretation == PHOTOMETRIC_CFA && dims[0] == 2 && dims[1] == 2
        && count == 4 && pattern[0] == 1 && pattern[1] == 0 && pattern[2] == 2 && pattern[3] == 1;
    TIFFClose(mosaic);
    check(tagged, "Bayer TIFF has incorrect CFA metadata");
    tiff = load_tiff(bayer_path);
    check(std::equal(std::begin(values), std::end(values), tiff.ptr<uint16_t>()), "TIFF demosaiced raw Bayer values");

    auto rgb_path = (out / "bayer.png").string();
    write_photo(bayer, {}, photo_png, rgb_path);
    check(cv::imread(rgb_path, cv::IMREAD_UNCHANGED).type() == CV_16UC3, "PNG did not demosaic Bayer");
    uint8_t samples[24] = {0, 17, 255};
    auto narrow = bayer;
    narrow.format = stream_raw8;
    narrow.pixels = std::make_shared<VideoFrame>(samples, sizeof(samples));
    write_photo(narrow, {}, photo_tiff, (out / "raw8.tiff").string());
    auto promoted = load_tiff((out / "raw8.tiff").string());
    check(promoted.type() == CV_16UC1 && promoted.ptr<uint16_t>()[2] == 255, "8-bit samples were rescaled");
    narrow.format = stream_yuv2;
    expect_error([&] { write_photo(narrow, {}, photo_tiff, bayer_path); }, "scientific output");

#ifdef WITH_CFITSIO
    auto fits_path = (out / "bayer.fits").string();
    write_photo(bayer, options, photo_fits, fits_path);
    fitsfile *file = nullptr;
    int status = 0, dimensions = 0, bitpix = 0, valid_data = 0, valid_header = 0;
    long axes[3] = {};
    char cfa[FLEN_VALUE], timestamp[FLEN_VALUE], instrument[FLEN_VALUE], alignment[FLEN_VALUE];
    double exposure = 0, gain = 0, temperature = 0;
    int ybin = 0, xbin = 0, counter = 0;
    uint16_t decoded[24] = {};
    fits_open_file(&file, fits_path.c_str(), READONLY, &status);
    check(status == 0, "FITS could not be opened");
    fits_get_img_param(file, 3, &bitpix, &dimensions, axes, &status);
    fits_read_img(file, TUSHORT, 1, 24, nullptr, decoded, nullptr, &status);
    fits_read_key(file, TSTRING, "BAYERPAT", cfa, nullptr, &status);
    fits_read_key(file, TSTRING, "DATE-END", timestamp, nullptr, &status);
    fits_read_key(file, TSTRING, "INSTRUME", instrument, nullptr, &status);
    fits_read_key(file, TSTRING, "BITALIGN", alignment, nullptr, &status);
    fits_read_key(file, TDOUBLE, "EXPTIME", &exposure, nullptr, &status);
    fits_read_key(file, TDOUBLE, "GAIN", &gain, nullptr, &status);
    fits_read_key(file, TDOUBLE, "CCD-TEMP", &temperature, nullptr, &status);
    fits_read_key(file, TINT, "XBINNING", &xbin, nullptr, &status);
    fits_read_key(file, TINT, "YBINNING", &ybin, nullptr, &status);
    fits_read_key(file, TINT, "FRAMENUM", &counter, nullptr, &status);
    fits_verify_chksum(file, &valid_data, &valid_header, &status);
    fits_close_file(file, &status);
    check(status == 0 && valid_data == 1 && valid_header == 1, "FITS headers or checksum are missing");
    check(bitpix == 16 && dimensions == 2 && axes[0] == 6 && axes[1] == 4, "FITS lost dimensions or depth");
    check(std::equal(std::begin(values), std::end(values), decoded), "FITS changed native Bayer samples");
    check(std::string(cfa) == "GRBG" && std::string(timestamp) == "2025-10-09T08:53:20.125"
          && std::string(instrument) == "Synthetic camera" && std::string(alignment) == "UNKNOWN",
          "Incorrect FITS acquisition metadata");
    check(exposure == 0.1235 && gain == 120 && temperature == -10.25
          && xbin == 2 && ybin == 2 && counter == 27, "Incorrect FITS camera settings");

    auto mono_fits_path = (out / "mono.fits").string();
    write_photo(mono, {}, photo_fits, mono_fits_path);
    fits_open_file(&file, mono_fits_path.c_str(), READONLY, &status);
    fits_read_key(file, TSTRING, "BAYERPAT", cfa, nullptr, &status);
    check(status == KEY_NO_EXIST, "Monochrome FITS has CFA metadata");
    status = 0;
    fits_close_file(file, &status);

    uint16_t colors[24 * 3];
    for(int i=0;i<24;i++) {
        colors[3*i] = values[i];
        colors[3*i+1] = 1024;
        colors[3*i+2] = 65535 - values[i];
    }
    auto color = mono;
    color.format = stream_rgb48;
    color.pixels = std::make_shared<VideoFrame>(colors, sizeof(colors));
    auto rgb_fits_path = (out / "color.fits").string();
    write_photo(color, {}, photo_fits, rgb_fits_path);
    fits_open_file(&file, rgb_fits_path.c_str(), READONLY, &status);
    fits_get_img_param(file, 3, &bitpix, &dimensions, axes, &status);
    uint16_t planes[24 * 3] = {};
    fits_read_img(file, TUSHORT, 1, 24 * 3, nullptr, planes, nullptr, &status);
    fits_close_file(file, &status);
    check(status == 0 && dimensions == 3 && axes[2] == 3, "FITS lost RGB dimensions");
    for(int i=0;i<24;i++) {
        check(planes[i] == colors[3*i+2] && planes[i+24] == colors[3*i+1] &&
              planes[i+48] == colors[3*i], "FITS changed RGB order or values");
    }
#endif
}
}

#ifdef WITH_CFITSIO
static void sensor_metadata_test(std::filesystem::path const &out)
{
    uint16_t values[24] = {0, 16, 32, 255 << 4, 2048 << 4, 4095 << 4};
    auto incoming = sensor_frame(values, 1);
    PhotoCapture capture;
    capture.start();
    PhotoMetadata metadata;
    metadata.offset = 0; // Zero is a valid camera setting.
    metadata.sensor = {3.8, 12, CamBitAlignment::msb, 4};
    auto request = capture.request(metadata);
    capture.offer(incoming);
    auto frame = capture.take(request);

    auto known = (out / "sensor.fits").string();
    write_photo(frame, {}, photo_fits, known);
    fitsfile *file = nullptr;
    int status = 0, adc = 0, shift = 0, bitpix = 0;
    double offset = -1, pitch = 0;
    char alignment[FLEN_VALUE];
    uint16_t decoded[24] = {};
    fits_open_file(&file, known.c_str(), READONLY, &status);
    check(status == 0, "Could not open FITS with sensor metadata");
    fits_read_key(file, TDOUBLE, "PIXPITCH", &pitch, nullptr, &status);
    fits_read_key(file, TDOUBLE, "OFFSET", &offset, nullptr, &status);
    fits_read_key(file, TINT, "BITPIX", &bitpix, nullptr, &status);
    fits_read_key(file, TINT, "ADCBITS", &adc, nullptr, &status);
    fits_read_key(file, TINT, "BITSHIFT", &shift, nullptr, &status);
    fits_read_key(file, TSTRING, "BITALIGN", alignment, nullptr, &status);
    fits_read_img(file, TUSHORT, 1, 24, nullptr, decoded, nullptr, &status);
    fits_close_file(file, &status);
    check(status == 0 && pitch == 3.8 && offset == 0 && bitpix == 16 && adc == 12 && shift == 4
          && std::string(alignment) == "MSB", "Incorrect FITS sensor metadata");
    check(std::equal(std::begin(values), std::end(values), decoded), "Sensor metadata changed sample values");

    auto unknown = (out / "unknown.fits").string();
    frame.metadata = {};
    write_photo(frame, {}, photo_fits, unknown);
    fits_open_file(&file, unknown.c_str(), READONLY, &status);
    check(status == 0, "Could not open FITS with unknown sensor metadata");
    fits_read_key(file, TSTRING, "BITALIGN", alignment, nullptr, &status);
    check(status == 0 && std::string(alignment) == "UNKNOWN", "Bit alignment was inferred from samples");
    for(auto key : {"OFFSET", "ADCBITS", "PIXPITCH", "BITSHIFT"}) {
        char card[FLEN_CARD];
        fits_read_card(file, key, card, &status);
        check(status == KEY_NO_EXIST, "FITS invented unavailable sensor metadata");
        status = 0;
    }
    fits_close_file(file, &status);
    check(status == 0, "Could not close FITS with unknown sensor metadata");
}
#endif

int main(int argc, char **argv)
{
    try {
        auto id = std::chrono::steady_clock::now().time_since_epoch().count();
        auto out = std::filesystem::temp_directory_path() / ("ols-photo-test-" + std::to_string(id));
        std::filesystem::create_directory(out);
        try {
            capture_test();
            encoding_test(out);
            auto driver_dir = argc > 1 ? std::filesystem::path(argv[1]) : std::filesystem::absolute(argv[0]).parent_path();
            resolution_test(out, driver_dir.string().c_str());
#ifdef WITH_CFITSIO
            sensor_metadata_test(out);
#endif
        }
        catch(...) {
            std::filesystem::remove_all(out);
            throw;
        }
        std::filesystem::remove_all(out);
        std::cout << "Photography tests passed\n";
    }
    catch(std::exception const &e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}

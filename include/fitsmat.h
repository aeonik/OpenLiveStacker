#pragma once
#include <opencv2/core.hpp>
#include "camera.h"
namespace ols {
    struct PhotoFrame;
    void save_photo_fits(cv::Mat const &image,std::string const &path,
                         PhotoFrame const &frame,CamBayerType bayer);
    std::pair<cv::Mat,CamBayerType> load_fits(std::string file);
}

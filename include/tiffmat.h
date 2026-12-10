#pragma once
#include <opencv2/core.hpp>
#include "camera.h"
namespace ols {
    void save_tiff(cv::Mat data,std::string file,bool bgr2rgb=true);
    void save_tiff(cv::Mat data,std::string file,bool bgr2rgb,CamBayerType bayer);
    cv::Mat load_tiff(std::string file,bool bgr2rgb=true);
}

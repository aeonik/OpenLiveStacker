#include "fitsmat.h"
#include <fitsio.h>
#include <iostream>
#include <cmath>
#include <ctime>
#include <cstdio>
#include "photography.h"

namespace ols {
    static void make_error(int code,char const *op,std::string const &file_name)
    {
        char buffer[256]={};
        fits_get_errstatus(code,buffer);
        throw CamError("Failed to read file " + file_name + " " + buffer + " doing " + op);
    }
    static void make_error(char const *error,std::string const &file_name)
    {
        throw CamError("Failed to read file " + file_name + ":" + error);
    }

    void save_photo_fits(cv::Mat const &image,std::string const &path,
                         PhotoFrame const &frame,CamBayerType bayer)
    {
        fitsfile *file = nullptr;
        int status = 0;
        try {
            fits_create_diskfile(&file,path.c_str(),&status);
            if(!status) {
                bool wide = image.depth() == CV_16U;
                long axes[] = {image.cols, image.rows, image.channels()};
                fits_create_img(file,wide ? USHORT_IMG : BYTE_IMG,
                                image.channels() == 3 ? 3 : 2,axes,&status);
                auto text_key = [&](char const *key,std::string const &value,char const *comment) {
                    fits_write_key_str(file,key,value.c_str(),comment,&status);
                };
                auto number_key = [&](char const *key,double value,char const *comment) {
                    if(std::isfinite(value))
                        fits_write_key_dbl(file,key,value,6,comment,&status);
                };
                if(std::isfinite(frame.timestamp) && frame.timestamp > 0 && frame.timestamp < std::min(253402300799.0, double(std::numeric_limits<std::time_t>::max()))) {
                    auto milliseconds = std::llround(frame.timestamp * 1000);
                    auto seconds = static_cast<std::time_t>(milliseconds / 1000);
                    std::tm utc{};
#ifdef _WIN32
                    bool valid = gmtime_s(&utc,&seconds) == 0;
#else
                    bool valid = gmtime_r(&seconds,&utc) != nullptr;
#endif
                    char date[32];
                    if(valid && std::strftime(date,sizeof(date),"%Y-%m-%dT%H:%M:%S",&utc)) {
                        char fraction[8];
                        std::snprintf(fraction,sizeof(fraction),".%03d",int(milliseconds % 1000));
                        text_key("DATE-END",std::string(date) + fraction,"Driver frame timestamp, UTC");
                    }
                }
                if(!frame.metadata.camera.empty())
                    text_key("INSTRUME",frame.metadata.camera,"Camera");
                text_key("ROWORDER","TOP-DOWN","First row of the camera buffer comes first");
                text_key("STREAM",stream_type_to_str(frame.format),"Camera stream format");
                if(bayer != bayer_na)
                    text_key("BAYERPAT",bayer_type_to_str(bayer),"CFA at the first sample");
                int bin = frame.metadata.bin;
                fits_write_key(file,TINT,"XBINNING",&bin,"Horizontal binning",&status);
                fits_write_key(file,TINT,"YBINNING",&bin,"Vertical binning",&status);
                int counter = frame.counter;
                fits_write_key(file,TINT,"FRAMENUM",&counter,"Driver frame number",&status);
                number_key("EXPTIME",frame.metadata.exposure_ms / 1000.0,"Exposure setting in seconds");
                number_key("GAIN",frame.metadata.gain,"Camera gain setting");
                number_key("CCD-TEMP",frame.metadata.temperature,"Reported sensor temperature in C");
                number_key("OFFSET",frame.metadata.offset,"Camera black level (control units)");
                auto const &sensor = frame.metadata.sensor;
                if(sensor.pixel_pitch_um > 0)
                    number_key("PIXPITCH",sensor.pixel_pitch_um,"Native photosite pitch in micrometers");
                if(sensor.adc_bits > 0)
                    fits_write_key_lng(file,"ADCBITS",sensor.adc_bits,"Camera-reported native ADC depth",&status);
                char const *alignment = "UNKNOWN";
                switch(sensor.alignment) {
                case CamBitAlignment::msb: alignment = "MSB"; break;
                case CamBitAlignment::lsb: alignment = "LSB"; break;
                case CamBitAlignment::unknown: break;
                }
                text_key("BITALIGN",alignment,"Documented sample bit alignment");
                if(sensor.bit_shift >= 0)
                    fits_write_key_lng(file,"BITSHIFT",sensor.bit_shift,"Camera/SDK left shift before FITS encoding",&status);


                LONGLONG count = LONGLONG(image.cols) * image.rows;
                for(int color=0;color<image.channels() && !status;color++) {
                    cv::Mat plane;
                    if(image.channels() == 1)
                        plane = image;
                    else
                        cv::extractChannel(image,plane,2-color); // FITS RGB planes, camera BGR samples
                    fits_write_img(file,wide ? TUSHORT : TBYTE,1 + color * count,count,plane.data,&status);
                }
                fits_write_chksum(file,&status);
            }
            if(file) {
                int close_status = 0;
                fits_close_file(file,&close_status);
                file = nullptr;
                if(!status)
                    status = close_status;
            }
            if(status) {
                char message[FLEN_STATUS];
                fits_get_errstatus(status,message);
                throw CamError(std::string("Failed to write FITS: ") + message);
            }
        }
        catch(...) {
            int ignored = 0;
            if(file)
                fits_close_file(file,&ignored);
            throw;
        }
    }

    std::pair<cv::Mat,CamBayerType> load_fits(std::string file)
    {
        fitsfile *fptr = nullptr;
        try {
            CamBayerType type=bayer_na;
            int status = 0;
            if(fits_open_file(&fptr,file.c_str(),READONLY,&status))
                make_error(status,"open",file);

            int bpp = 0,naxes = 0;
            long dims[3]={};
            if(fits_get_img_param(fptr,3,&bpp,&naxes,dims,&status)) 
                make_error(status,"get img param",file);
            
            if(naxes != 2 && naxes !=3)
                make_error("Expecting 2/3 axis image",file);

            if(naxes == 2)
                dims[2] = 1;
            if(naxes == 3 && dims[2] != 3)
                make_error("Expecting 3 axis to have dimention == 3/RGB",file);

            
            int npixels = dims[0]*dims[1]*dims[2];
            static constexpr int bufsize = 256;
            float buf[bufsize];
            long fp = 1;
            float nullval=0;
            int anynull;
            cv::Mat m(dims[1],dims[0],
                (bpp == 8 ? 
                      (naxes == 3 ? CV_8UC3 : CV_8UC1) 
                    : (naxes == 3 ? CV_16UC3 : CV_16UC1))
            );
            int plane_size = dims[0]*dims[1];
            while(npixels > 0) {
                int count = std::min(npixels,bufsize);
                if(fits_read_img(fptr,TFLOAT,fp,count,&nullval,buf,&anynull,&status))
                    make_error(status,"read_img",file);
                int pos = fp - 1;
                if(bpp == 8) {
                    unsigned char *data = (unsigned char *)m.data;
                    if(dims[2] == 1) {
                        for(int i=0;i<count;i++)
                            data[i + pos] = buf[i];
                    }
                    else {
                        for(int i=0;i<count;i++) {
                            int color = (i + pos) / plane_size;
                            int pix   = (i + pos) % plane_size;
                            data[pix*3 + (2-color)] = buf[i];
                        }
                    }

                }
                else {
                    uint16_t *data = (uint16_t *)m.data;
                    if(dims[2] == 1) {
                        for(int i=0;i<count;i++)
                            data[i + pos] = buf[i];
                    }
                    else {
                        for(int i=0;i<count;i++) {
                            int color = (i + pos) / plane_size;
                            int pix   = (i + pos) % plane_size;
                            data[pix*3 + (2-color)] = buf[i];
                        }
                    }
                }
                fp+=count;
                npixels-=count;

            }

            // FIXME later - test keyword exist to prevent errors
            char bayer[64]={};
            int blen=0;
            if(0 == fits_read_string_key(fptr,"BAYERPAT",1,sizeof(bayer),bayer,&blen,nullptr,&status)) {
                if(blen > 0)
                    type = bayer_type_from_str(bayer);
            }
        
            // Close
            fits_close_file(fptr,&status);
            fptr = nullptr;
            return std::make_pair(m,type);
        }
        catch(...) {
            int status = 0;
            if(fptr)
                fits_close_file(fptr,&status);
            throw;
        }
    }
    
} // ols

#if 0

int main(int argc,char **argv)
{
   try {
       std::pair<cv::Mat,ols::CamBayerType> r=ols::load_fits(argv[1]);
       std::cerr << r.first.rows<<"x"<<r.first.cols << " for " << r.first.elemSize1() << " Bayer=" << bayer_type_to_str(r.second)<< std::endl;
   }
   catch(std::exception const &e) {
       std::cerr << "ERROR:!" << e.what() << std::endl;
   }
}

#endif

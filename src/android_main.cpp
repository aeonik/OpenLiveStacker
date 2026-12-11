#include "ols.h"
#include "plate_solver.h"
#include "util.h"
#include "allocator.h"
#include <sstream>
#include <booster/log.h>
#include <android/log.h>
#include <unistd.h>
#define LOG(format, ...) __android_log_print(ANDROID_LOG_ERROR, "UVC", "[%s:%d/%s] " format "\n", basename(__FILE__), __LINE__, __FUNCTION__, ##__VA_ARGS__)

namespace ols {
    class AndroidSink : public booster::log::sink {
    public:
        virtual void log(booster::log::message const &m) 
        {
            int prio = ANDROID_LOG_DEBUG;
            if(m.level() <= booster::log::error)
                prio = ANDROID_LOG_ERROR;
            else if(m.level() <= booster::log::info)
                prio = ANDROID_LOG_INFO;
            __android_log_print(prio,"OLS","[%s:%d]:%s",m.file_name(),m.file_line(),m.log_message().c_str());
        }
    };
}


extern "C" {
    static char ols_andoid_error_str[1024];
    static std::mutex g_stacker_lock;
    static std::shared_ptr<ols::OpenLiveStacker> g_stacker;

    static std::shared_ptr<ols::OpenLiveStacker> current_stacker()
    {
        std::lock_guard<std::mutex> lock(g_stacker_lock);
        return g_stacker;
    }

    struct AndroidPhoto {
        std::shared_ptr<ols::PhotoCapture> capture;
        ols::PhotoCapture::Ticket ticket;
    };

    void *ols_android_photo_request(int formats,char const *format_id,int *preview_lost,char *error,int error_size)
    {
        std::string preview_error;
        *preview_lost = 0;
        try {
            auto stacker = current_stacker();
            if(!stacker)
                throw ols::CamError("Camera service is stopped");
            std::unique_ptr<AndroidPhoto> shot(new AndroidPhoto);
            shot->capture = stacker->photography();
            shot->ticket = stacker->request_photo(format_id, formats & (ols::photo_tiff | ols::photo_fits),
                                                   preview_error);
            *preview_lost = !preview_error.empty();
            snprintf(error,error_size,"%s",preview_error.c_str());
            return shot.release();
        }
        catch(std::exception const &e) {
            *preview_lost = !preview_error.empty();
            snprintf(error,error_size,"%s%s%s",e.what(),preview_error.empty() ? "" : "\n",preview_error.c_str());
            return nullptr;
        }
    }

    int ols_android_photo_save(void *request,char const *base,int formats,
                               int stretch,int rotation,int mirror,char *error,int error_size)
    {
        std::unique_ptr<AndroidPhoto> shot(static_cast<AndroidPhoto *>(request));
        try {
            auto frame = shot->capture->take(shot->ticket);
            shot.reset();
            ols::PhotoOptions options;
            options.stretch = stretch != 0;
            options.rotation = rotation;
            options.mirror = mirror != 0;
            struct Output { ols::PhotoOutput format; char const *extension; };
            Output outputs[] = {
                {ols::photo_png, ".png"}, {ols::photo_jpeg, ".jpg"},
                {ols::photo_tiff, ".tiff"}, {ols::photo_fits, ".fits"},
                {ols::photo_thumbnail, ".thumb.jpg"}
            };
            int written = 0;
            std::string errors;
            for(auto output : outputs) {
                bool thumbnail = output.format == ols::photo_thumbnail;
                if(thumbnail ? !written : !(formats & output.format))
                    continue;
                auto path = std::string(base) + output.extension;
                try {
                    ols::write_photo(frame,options,output.format,path);
                    written |= output.format;
                }
                catch(std::exception const &e) {
                    unlink(path.c_str());
                    if(!thumbnail) {
                        if(!errors.empty())
                            errors += "; ";
                        errors += std::string(output.extension + 1) + ": " + e.what();
                    }
                }
            }
            snprintf(error,error_size,"%s",errors.c_str());
            return written;
        }
        catch(std::exception const &e) {
            snprintf(error,error_size,"%s",e.what());
            return 0;
        }
    }
    char const *ols_android_error()
    {
        return ols_andoid_error_str;
    }

    int ols_android_get_frames_count()
    {
        return ols::OpenLiveStacker::get_frames_count();
    }

    int ols_android_init(
            char const *data_path,          /// Path to data location
            char const *document_root,      /// Document root for html files
            char const *usr_path,           /// Path to /usr simulation
            char const *http_ip,            /// IP to bind to, default should be 127.0.0.1
            int http_port,                  /// port to bind to, default should be 8080
            int mem_limit_mb,               /// memory size limit in MB, 0 for no limit
            char const *driver_dir,         /// location of OLS drivers to load from
            char const *driver,             /// driver name
            char const *driver_config,      /// driver config option
            int driver_parameter,           /// FD for UVC camera, or CameraID for ASI
            int debug_driver)               /// 1 if need extra logging for camera driver
    {
        std::lock_guard<std::mutex> lock(g_stacker_lock);
        if(g_stacker) {
            snprintf(ols_andoid_error_str,sizeof(ols_andoid_error_str),"Camera service is already active");
            return 1;
        }
        try {
            static bool configured = false;
            if(!configured) {
                booster::shared_ptr<booster::log::sink> logger(new ols::AndroidSink());
                booster::log::logger::instance().add_sink(logger);
                configured = true;
            }
            BOOSTER_ERROR("ols") <<"Loading " << driver << " from " << driver_dir << " with config " << (driver_config ? driver_config : "");

            std::string dp = data_path;
            ols::make_dir(dp);
            fflush(stderr);
            FILE *fe=fopen(std::string(dp + "/stderr.txt").c_str(),"w");
            if(fe) {
                dup2(fileno(fe),2);
                fclose(fe);
            }
            fprintf(stderr,"Testing stderr\n");
            dp += "/debug";
            ols::make_dir(dp);
            std::string camera_log = dp + "/" + driver + "_camera.log"; 
            rename(camera_log.c_str(),(camera_log + ".1").c_str());

            ols::AllocatorGuard wgrd(mem_limit_mb > 0);

            ols::CameraDriver::load_driver(driver,driver_dir,driver_config,camera_log,debug_driver);
            BOOSTER_ERROR("ols") <<"Driver loaded" << driver;
            ols::OpenLiveStacker::disableCVThreads();
            std::string astap_exe = driver_dir + std::string("/libastap_cli.so");
            std::string astap_db = data_path + std::string("/db");
            std::string astap_tmp = data_path + std::string("/debug");
            ols::PlateSolver::init(astap_db,astap_exe,astap_tmp);

            /// configure locations
            setenv("HOME",data_path,1);
            setenv("INDIPREFIX",usr_path,1);
            setenv("INDI_MATH_PLUGINS_DIRECTORY",driver_dir,1);

            g_stacker.reset(new ols::OpenLiveStacker(data_path));
            g_stacker->config_libdir(driver_dir);
            g_stacker->http_port = http_port;
            g_stacker->mem_limit_mb = mem_limit_mb;
            g_stacker->http_ip = http_ip;
            g_stacker->document_root = document_root;
            g_stacker->init(driver,driver_parameter);
            BOOSTER_INFO("ols") << "Service created";
        }
        catch(std::exception const &e) {
            LOG("OLS INIT FAILED %s",e.what());
            snprintf(ols_andoid_error_str,sizeof(ols_andoid_error_str),"Init Failed:%s",e.what());
            g_stacker.reset();
            return 1;
        }
        return 0;
    }

    void ols_write_to_log(char const *message)
    {
        try {
            BOOSTER_ERROR("ols") <<"Log from the app:" << message;
        }
        catch(std::exception const &e) {
            LOG("OLS INIT FAILED %s",e.what());
        }
    }

    int ols_android_run()
    {
        auto stacker = current_stacker();
        auto clear_stacker = [&] {
            std::lock_guard<std::mutex> lock(g_stacker_lock);
            if(g_stacker == stacker)
                g_stacker.reset();
        };
        try {
            if(!stacker) {
                snprintf(ols_andoid_error_str,sizeof(ols_andoid_error_str),"Stacker had not started yet");
                return 1;
            }
            BOOSTER_INFO("ols") << "Starting service on " << stacker->http_ip << ":" << stacker->http_port;
            stacker->run();
            clear_stacker();
        }
        catch(std::exception const &e) {
            std::ostringstream ss;
            ss << booster::trace(e);
            LOG("GOT exception %s: %s",e.what(),ss.str().c_str());
            BOOSTER_ERROR("ols") << "Camera service failed: " << e.what();
            snprintf(ols_andoid_error_str,sizeof(ols_andoid_error_str),"Run Failed:%s",e.what());
            clear_stacker();
            return 1;
        }
        catch(...) {
            LOG("GOT Unknown exception");
            clear_stacker();
            return 1;
        }
        return 0;
    }
    
    int ols_android_shutdown()
    {
        auto stacker = current_stacker();
        if(!stacker) {
            snprintf(ols_andoid_error_str,sizeof(ols_andoid_error_str),"Stacker had not started yet");
            return 1;
        }
        try {
            stacker->shutdown();
        }
        catch(std::exception const &e) {
            snprintf(ols_andoid_error_str,sizeof(ols_andoid_error_str),"Run Failed:%s",e.what());
            return 1;
        }
        return 0;
    }
}

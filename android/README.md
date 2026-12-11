# OpenLiveStacker Photography for Android

Select a camera in the launcher. Photography opens a full-screen live preview. Tap the white shutter or press Volume Up. Each accepted press saves one complete frame delivered by the camera driver. Shutter feedback appears immediately. Up to three photos can be pending or saving, with one camera mode change at a time.

Pinch the live preview to zoom up to 16×, drag to pan, and double-tap to fit the preview. Zoom changes only the display. Preview and photo framing come from the camera resolution settings.

Use **Camera** to set **Preview** and **Photo** resolutions independently. Each choice includes the camera format and binning. On an ASI1600MM Pro, a fresh preview defaults to the centered 1552×1168 Mono16 region, and photos default to 4656×3520 Mono16. The smaller preview transfers about one ninth as many sensor bytes. The ASI SDK requires stopping video to change the region size. The preview holds the last frame during a resolution change and resumes as soon as the camera delivers the photo frame and switches back. Equal resolutions capture directly from the running stream.

The format button selects any combination of PNG, JPEG, 16-bit TIFF, and FITS, and controls preview stretch, rotation, and mirroring. With **Match preview stretch and orientation** selected, PNG and JPEG use those settings. Linear PNG keeps the depth of a 16-bit stream. JPEG uses an 8-bit display rendition. TIFF and FITS preserve the delivered samples, including the original Bayer mosaic and its CFA pattern. TIFF stores 8-bit inputs in 16-bit samples with the same integer values. Scientific formats are available for Mono, RAW, and RGB streams. Select PNG or JPEG when the camera delivers MJPEG or YUYV.

The status reports saved filenames. Conventional images go to **Pictures/OpenLiveStacker** and appear in the Android gallery. TIFF and FITS go to **Download/OpenLiveStacker**. The most recent shot has a thumbnail. Use **Photos** to open either directory in the Android document picker. Android 7–9 use the public storage directories and ask for write permission on the first capture. **Advanced** opens the existing astrophotography UI against the same camera service.

## Frame path

The camera driver reports a borrowed `CamFrame` through its stream callback. The ASI driver gets that buffer from `ASIGetVideoData`. `OpenLiveStacker::handle_video_frame` first offers the frame to the pending shutter queue, then applies the existing preview rate and backlog limits. A selected frame is copied before the callback returns. The preview can share that copy. VideoGenerator still generates the live JPEG, and the native photo preview reads the existing multipart stream. The advanced UI continues to use the same camera controls and processing endpoints.

The shutter worker registers requests in order. When the resolutions differ, that worker stops preview acquisition, accepts one complete frame matching the selected photo mode, and restores the preview stream. The save worker encodes the acquired frame with OpenCV, libtiff, or CFITSIO, then publishes it using MediaStore. Stopping or changing the stream cancels requests still waiting for frames. Previously acquired frames can finish saving. FITS records the driver frame timestamp in `DATE-END`, the camera name, binning, frame number, stream format, Bayer pattern if present, and available exposure, gain, and temperature settings reported by the camera API. A setting can change during an exposure, so those values describe the settings available to the application.

FITS also records the camera's black-level setting (`OFFSET`, in camera control units), native photosite pitch (`PIXPITCH`, in micrometers before binning), and SDK-reported native ADC depth (`ADCBITS`). `BITPIX` still describes the FITS sample container. `BITALIGN` reports the documented sample alignment or `UNKNOWN`. `BITSHIFT` records a known camera/SDK left shift. The ASI1600MM Pro’s unbinned Mono16 stream records `MSB` and a shift of four when the SDK confirms normal-speed 12-bit operation. Other modes retain `UNKNOWN` where their alignment is unconfirmed. The writer preserves the delivered samples and uses the standard FITS unsigned-integer representation. These headers describe the reported settings and sample format and cannot establish upstream processing history.

[ZWO camera and readout specifications](https://i.zwoastro.com/zwo-website/manuals/ASI1600_Manual_EN_V1.5.pdf) · [ZWO's 12-bit RAW16 range](https://bbs.zwoastro.com/d/7616-asi1600mm-cool-saturation) · [CFITSIO unsigned integers](https://heasarc.gsfc.nasa.gov/docs/software/fitsio/c/c_user/node23.html)

## Build

Use Linux, JDK 21, Gradle 9.3.1, Android SDK Platform 36, Build Tools 36.1.0, NDK 29.0.14206865, CMake, Ninja, Git, GitHub CLI, curl, unzip, Python 3 and the CFITSIO, libtiff and libnova development headers. Set `OLS_SYSTEM_INCLUDE` if the headers live outside `/usr/include`. Make sure GitHub CLI can download public releases. Run from the repository root.

```sh
ANDROID_HOME=/path/to/Android/Sdk GRADLE=/path/to/gradle android/build-apk.sh
adb install -r android/build/OpenLiveStacker-Photography.apk
```

The script verifies the upstream Beta 52 package checksum, stages its camera SDKs, other native dependencies and license notices, rebuilds the OLS core and the ASI and simulation drivers for both ARM architectures, and builds and verifies a debug-signed APK. The ZWO Java binding comes from the same release as its native library. You may supply the matching vendor JAR through `ZWO_JAR`. The application ID is `org.openlivestacker.photography`, so the APK can be installed alongside the upstream app. The fork runs its camera service on `127.0.0.1:18080`, separate from the upstream app’s port 8080. Close the upstream app before opening the same physical USB camera from the fork. The Android wrapper source is based on Artyom Beilis's GPLv3 `indi_support` branch at commit `1a80ee139801061c7cf8040d06014fea838a7613`. The OLS license, exceptions and attribution remain in the repository root and are included in the APK.

## Verification

Build the desktop CMake project with CFITSIO enabled and run:

```sh
ctest --test-dir build --output-on-failure
build/test_indigo_format_parsing
```

The photography test exercises first-frame selection, partial frames, three queued shutter presses during streaming, buffer reuse, stream errors, write errors, monochrome and Bayer data, unsigned sample values, CFA tags, dimensions, FITS metadata, and checksum verification. It also tests repeated full-sensor captures from a simulated cropped stream and verifies preview restoration, the Bayer phase, and exact sample readback. A known 12-bit alignment is checked alongside samples with missing metadata.

The debug APK was tested in an Android 15 emulator using the bundled JPEG simulator and a synthetic 16-bit Bayer sequence. Testing covered the on-screen and Volume Up shutters, continued streaming through successive captures, the advanced view, simultaneous publication of PNG, JPEG, TIFF and FITS, exact scientific sample readback, and a forced write failure while preview remained live. The ASI1600MM Pro, physical USB permission exchange and detach, camera-side gain and binning, and the Android 7–9 storage path require device testing.

For separate resolutions, Android 15 captured three 4656×3520 Mono16 JPEG and FITS pairs from a 1552×1172 simulated preview. Every FITS sample and exposure setting matched the fixture. At simulated exposures of 50, 200, and 500 ms the preview stream restarted after 306, 325, and 953 ms, respectively. The first new preview image followed after about 0.46, 0.65, and 1.57 seconds from the start of the switch. Equal-resolution capture stayed in the cropped stream. These timings measure the simulator and Android pipeline. The ASI1600MM Pro's actual switch and USB readout times remain unmeasured.

The standalone legacy binning source does not compile against the repository’s current binning API. The interactive camera harness requires a registered driver, and the plate solver harness requires an ASTAP executable and database.

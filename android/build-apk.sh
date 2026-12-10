#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
set -euo pipefail

root=$(cd "$(dirname "$0")/.." && pwd)
build="$root/android/build"
sdk=${ANDROID_SDK_ROOT:-${ANDROID_HOME:?Set ANDROID_HOME to the Android SDK directory}}
export ANDROID_HOME="$sdk" ANDROID_SDK_ROOT="$sdk"
ndk=${ANDROID_NDK_HOME:-"$sdk/ndk/29.0.14206865"}
gradle=${GRADLE:-gradle}
jobs=${JOBS:-4}
headers="$build/headers"
staged="$build/staged"
deps="$build/deps"
mkdir -p "$headers" "$staged" "$deps"

# The published Android package supplies the camera SDKs and the existing
# Android third-party libraries. The OLS core, ASI and simulation drivers are rebuilt.
download() {
    local repository=$1 tag=$2 name=$3 checksum=$4
    if [[ ! -f "$deps/$name" ]]; then
        gh release download "$tag" --repo "$repository" --pattern "$name" --dir "$deps"
    fi
    (cd "$deps" && printf '%s  %s\n' "$checksum" "$name" | sha256sum --check)
}

checkout() {
    local url=$1 revision=$2 destination=$3
    if [[ ! -d "$destination/.git" ]]; then
        git init -q "$destination"
        git -C "$destination" fetch -q --depth 1 "$url" "$revision"
        git -C "$destination" checkout -q --detach FETCH_HEAD
    fi
}

cd "$root"
git submodule update --init --depth 1
download artyom-beilis/OpenLiveStacker beta52 open-live-stacker-beta-52.apk \
    b83f85f9bbc5b41cdd691a20056b696fded3f7dbcaf478c7e8e491778fbe9ae9
baseapk="$deps/open-live-stacker-beta-52.apk"
# Extract input libraries separately so a failed build can't repackage an old core.
mkdir -p "$deps/beta52"
unzip -qo "$baseapk" 'assets/*' 'lib/*' -d "$deps/beta52"

if [[ -n ${ZWO_JAR:-} ]]; then
    cp "$ZWO_JAR" "$deps/zwocamera.jar"
elif [[ ! -f "$deps/zwocamera.jar" ]]; then
    # Keep the exact Java/JNI pairing shipped by upstream. The upstream app
    # classes aren't imported from the APK.
    download pxb1988/dex2jar v2.4 dex-tools-v2.4.zip \
        ee7c45eb3c1d2474a6145d8d447e651a736a22d9664b6d3d3be5a5a817dda23a
    unzip -qo "$deps/dex-tools-v2.4.zip" -d "$deps"
    bash "$deps/dex-tools-v2.4/d2j-dex2jar.sh" --force --output "$deps/vendors.jar" "$baseapk"
    mkdir -p "$deps/zwo"
    unzip -qo "$deps/vendors.jar" 'com/zwo/*' -d "$deps/zwo"
    jar cf "$deps/zwocamera.jar" -C "$deps/zwo" com/zwo
fi

checkout https://github.com/artyom-beilis/cppcms.git ed37eda617f84f4250e4e81e2b9f83e619f57929 "$deps/cppcms-beta52"
checkout https://github.com/opencv/opencv.git b0dc474160e389b9c9045da5db49d03ae17c6a6b "$deps/opencv"
checkout https://github.com/artyom-beilis/indi.git 0356dd962d69b358abbf35dc58c0c816dd1b9059 "$deps/indi"
checkout https://gitlab.com/libtiff/libtiff.git refs/tags/v4.5.0 "$deps/tiff"
if [[ ! -f "$headers/ASICamera2.h" ]]; then
    curl -fLsS https://raw.githubusercontent.com/indilib/indi-3rdparty/d53fca4d195abc03f8d699c2465b897092448403/libasi/ASICamera2.h \
        -o "$headers/ASICamera2.h"
fi

# System development headers supply the C-only configuration and API declarations.
system_include=${OLS_SYSTEM_INCLUDE:-/usr/include}
cp "$system_include"/{fitsio.h,longnam.h,tiffconf.h,tiffvers.h} "$headers/"
cp "$deps/tiff/libtiff"/{tiff.h,tiffio.h} "$headers/"
ln -sfn "$system_include/libnova" "$headers/libnova"
mkdir -p "$headers/libindi" "$headers/opencv4"
find "$deps/indi/libs" "$deps/indi/indiserver" -name '*.h' \
    -exec cp --target-directory="$headers/libindi" {} +
sed -e 's/@CMAKE_INDI_VERSION_MAJOR@/2/g' -e 's/@CMAKE_INDI_VERSION_MINOR@/1/g' \
    -e 's/@CMAKE_INDI_VERSION_RELEASE@/0/g' "$deps/indi/libs/indicore/indiapi.h.in" > "$headers/libindi/indiapi.h"
cp -a "$deps/opencv/modules/"{core,imgproc,imgcodecs}/include/opencv2 "$headers/opencv4/"
printf '%s\n' '#pragma once' '#define HAVE_OPENCV_CORE' '#define HAVE_OPENCV_IMGPROC' \
    '#define HAVE_OPENCV_IMGCODECS' > "$headers/opencv4/opencv2/opencv_modules.hpp"

cxxflags=(-G Ninja -DCMAKE_POLICY_VERSION_MINIMUM=3.5 -DCMAKE_CXX_STANDARD=17
    "-DCMAKE_TOOLCHAIN_FILE=$ndk/build/cmake/android.toolchain.cmake" -DANDROID_PLATFORM=android-24)
strip="$ndk/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-strip"
for abi in arm64-v8a armeabi-v7a; do
    native="$build/native/$abi"
    prerelease="$deps/beta52/lib/$abi"
    opencv="$build/opencv/$abi"
    include="$build/includes/$abi"
    mkdir -p "$opencv/lib" "$opencv/include" "$include"
    ln -sfn "$headers/opencv4" "$opencv/include/opencv4"
    ln -sf "$prerelease"/libopencv_*.so "$opencv/lib/"
    cp -a "$deps/cppcms-beta52/cppcms" "$deps/cppcms-beta52/booster/booster" "$include/"
    cmake -S "$deps/cppcms-beta52" -B "$build/cppcms-beta52/$abi" "${cxxflags[@]}" "-DANDROID_ABI=$abi" \
        -DDISABLE_PCRE=ON -DDISABLE_ICU_LOCALE=ON -DDISABLE_OPENSSL=ON -DDISABLE_GCRYPT=ON -DDISABLE_STATIC=ON
    cp "$build/cppcms-beta52/$abi/cppcms/config.h" "$include/cppcms/"
    cp "$build/cppcms-beta52/$abi/booster/booster/build_config.h" "$include/booster/"
    cmake -S "$root" -B "$native" "${cxxflags[@]}" "-DANDROID_ABI=$abi" \
        "-DCMAKE_FIND_ROOT_PATH=$build" "-DCMAKE_INCLUDE_PATH=$include;$headers" \
        "-DCMAKE_LIBRARY_PATH=$prerelease" "-DOPENCV_ROOT=$opencv" \
        -DUSE_INDI_AS_LIBRARY=ON "-DINDI_HEADER=$headers"
    cmake --build "$native" --target ols ols_driver_asi ols_driver_sim -j "$jobs"
    mkdir -p "$staged/lib/$abi"
    cp -a "$prerelease/." "$staged/lib/$abi/"
    # JNA's AAR supplies the matching jnidispatch binary.
    rm -f "$staged/lib/$abi/libjnidispatch.so"
    for module in ols ols_driver_asi ols_driver_sim; do
        "$strip" --strip-unneeded "$native/lib$module.so" -o "$staged/lib/$abi/lib$module.so"
    done
done

mkdir -p "$staged/assets"
cp -a "$deps/beta52/assets/." "$staged/assets/"
cp -a "$root/www-data/." "$staged/assets/www-data/"
cp -a "$root/sim/." "$staged/assets/sim-data/"
cp "$root/LICENSE" "$staged/assets/gpl-3.0.txt"
cp "$root/copyright.txt" "$staged/assets/copyright.txt"
"$gradle" -p "$root/android" :app:assembleDebug
cp "$root/android/app/build/outputs/apk/debug/app-debug.apk" "$build/OpenLiveStacker-Photography.apk"
"$sdk/build-tools/36.1.0/apksigner" verify --print-certs "$build/OpenLiveStacker-Photography.apk"

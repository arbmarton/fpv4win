# WiFi Broadcast FPV client for Windows platform.

fpv4win is an app for Windows that packages multiple components together to decode an H264/H265 video feed broadcasted by wfb-ng over the air.


- [devourer](https://github.com/openipc/devourer): A userspace rtl8812au driver initially created by [buldo](https://github.com/buldo) and converted to C by [josephnef](https://github.com/josephnef) .
- [wfb-ng](https://github.com/svpcom/wfb-ng): A library that allows broadcasting the video feed over the air.

Supported rtl8812au WiFi adapter only.

It is recommended to use with [OpenIPC](https://github.com/OpenIPC) FPV

![img.png](img/img.png)

### Usage
- 1. Download [Zadig](https://github.com/pbatard/libwdi/releases/download/v1.5.0/zadig-2.8.exe)
- 2. Repair the libusb driver (you may need to enable [Options] -> [List All Devices] to show your adapter).

    ![img.png](img/img1.png)

- 3. Install [vcredist_x64.exe](https://aka.ms/vs/17/release/vc_redist.x64.exe)
- 4. Select your 8812au adapter.
- 5. Select your WFB key.
- 6. Select your drone channel.
- 7. Enjoy!

### Delay test

![img.png](img/delay.png)

### Todo
- OSD
- Hardware acceleration decoding
- ~~Record MP4 file~~
- ~~Capture frame to JPG~~
- Stream to RTMP/RTSP/SRT/WHIP server
- Receive multiple video streams using a single adapter
- ONVIF/GB28181/SIP client

### How to build
- Windows: take a look at
[GithubAction](https://github.com/openipc/fpv4win/blob/main/.github/workflows/msbuild.yml)
- macOS (Apple Silicon, Homebrew):
  ```sh
  brew install cmake pkg-config qt@5 ffmpeg sdl2 libsodium libusb
  git submodule update --init
  cmake -S . -B build-mac -G "Unix Makefiles" -DCMAKE_BUILD_TYPE=Release
  cmake --build build-mac -j8
  cd build-mac && ./fpv4win
  ```
  No driver setup is needed on macOS: the RTL8812AU adapter is accessed directly through libusb.
  Video is decoded with VideoToolbox (GPU) when available, falling back to software decoding.
  The decoded frames are uploaded as NV12 textures and converted to RGB in the OpenGL shader.

  VideoToolbox does not conceal errors: a frame with lost data is dropped and playback resumes at the
  next IDR frame, where the software decoder would show a corrupted frame instead. If your link is
  very lossy you can force software decoding by adding this to `config.ini` next to the binary:
  ```ini
  [config]
  hwDecode=0
  ```
- Linux (Ubuntu 24.04 or newer):
  ```sh
  sudo apt install build-essential cmake pkg-config git \
      qtbase5-dev qtdeclarative5-dev qtmultimedia5-dev \
      qml-module-qtquick-controls2 qml-module-qt-labs-platform qt5-gtk-platformtheme \
      libavcodec-dev libavformat-dev libavutil-dev libswscale-dev libswresample-dev \
      libsdl2-dev libsodium-dev libusb-1.0-0-dev
  git submodule update --init
  cmake -S . -B build-linux -DCMAKE_BUILD_TYPE=Release
  cmake --build build-linux -j$(nproc)
  cd build-linux && ./fpv4win
  ```
  Ubuntu 22.04 and older are not supported out of the box: the code needs FFmpeg 5.1+ and a compiler
  with `<format>` (GCC 13+), which those releases don't ship.

  The adapter is accessed directly through libusb, so no kernel driver is needed (if one is loaded it is
  detached when the stream starts). To use the adapter without root, install the udev rule and re-plug it:
  ```sh
  sudo cp linux/99-fpv4win-rtl8812au.rules /etc/udev/rules.d/
  sudo udevadm control --reload-rules && sudo udevadm trigger
  ```
  Video is decoded with VAAPI when available (install `intel-media-va-driver` or `mesa-va-drivers` for
  your GPU), falling back to software decoding; `hwDecode=0` in `config.ini` forces software decoding.

### Tests (macOS)
`tests/` contains a decoder test and an end-to-end render test. They need the `ffmpeg` CLI
(for generating clips and acting as an RTP sender) and must be built with the tests option:
```sh
cmake -S . -B build-mac -DCMAKE_BUILD_TYPE=Release -DFPV4WIN_BUILD_TESTS=ON
cmake --build build-mac -j8
tests/run_tests.sh build-mac
```
The decoder test checks that every VideoToolbox frame (H.264, H.265, 8/10-bit, B-frames) is
bit-exact with a software decode, then streams RTP over UDP through an SDP file exactly like the
app does, joining mid-GOP, with and without simulated packet loss. The render test plays the RTP
stream through the real Qt Quick player and checks the window content.

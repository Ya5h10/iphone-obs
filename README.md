# IphoneOBS

Several iPhones on the same Wi-Fi, each as its own OBS video source. The phone is the TCP server. OBS discovers it with a UDP broadcast and connects. Video only: no microphone permission, no audio track, no NDI, SRT, or WebRTC.

The picture is 1920×1080 at 30 fps, H.264 Baseline, no B-frames, a keyframe about every second, about 6 Mbps. The wire format is in [PROTOCOL.md](PROTOCOL.md).

```
iphone-obs/
  README.md
  PROTOCOL.md
  ios/          IphoneOBS Xcode app
  plugin/       CMake OBS plugin, source id iphone_obs_camera
  protocol/     framing.c plus a C/Python round-trip test
```

## Install the iPhone app

You need a Mac with Xcode 14 or newer, a physical iPhone (the simulator has no camera), and an Apple Developer account. The app builds with Xcode 27.2 for iPhone and for the simulator. It has not been run on a physical iPhone yet.

1. In the Apple Developer portal, register an App ID for `com.iphoneobs.app` (change the bundle id in the target if you prefer another one).
2. Add the **Multicast Networking** capability to that App ID. Apple gates `com.apple.developer.networking.multicast`; request it at [developer.apple.com/contact/request/networking-multicast](https://developer.apple.com/contact/request/networking-multicast) if the toggle is missing. The app will not install until the provisioning profile includes it, and UDP discovery will not leave the phone without it.
3. Open `ios/IphoneOBS.xcodeproj`. Select the IphoneOBS target, set your Team, and leave **Automatically manage signing** on.
4. Run on the iPhone. Allow the camera and local network prompts. There is no microphone prompt.
5. Hold the phone in landscape. The back camera is locked to 1920×1080 at 30 fps and the encoded frames stay landscape (a portrait rotation would become 1080×1920).
6. Edit the device name if you want, then tap **Start streaming**. The screen shows the listen port and how many OBS computers are connected. Leave the app in the foreground; iOS suspends the camera in the background.

On iOS 16 and later, `UIDevice.name` is often just "iPhone" unless you also have the user-assigned device name entitlement. Type the name you want before starting. It is fixed while streaming.

Each phone picks an ephemeral TCP port and broadcasts a beacon once a second to `255.255.255.255:47821`, and also to each interface's broadcast address. The beacon carries the port, 1920, 1080, 30, and the name.

## Add one OBS source per phone

1. Start streaming on every phone. Confirm each one shows a listen port.
2. In OBS, Sources → **+** → **iPhone OBS Camera**.
3. Choose the phone. The list is filled from UDP beacons. A phone that has been silent for 3 seconds disappears. Press **Refresh** if you opened the dialog before the first beacon.
4. Repeat **+** for each other phone. One source instance is one phone. Do not try to put two phones on one source.
5. The source is async and unbuffered. It shows nothing until a frame decodes, and it shows nothing again after the TCP session drops. When that phone beacons again, the source reconnects, including after the phone restarts onto a new port. If Wi-Fi stalls, the plugin drops late frames and resumes on the next keyframe instead of growing a decode queue.
6. More than one OBS machine, or more than one source, may connect to the same phone. Each connection gets the same bitstream. A slow client does not block the others: the phone drops frames for that socket until the next keyframe.

Allow OBS through the firewall on UDP 47821 and outbound TCP to the phones. The access point must not isolate clients, or the broadcast and the TCP session never meet.

## Build the plugin

One C++ codebase (`plugin/`) builds the module `iphone_obs_camera` for macOS (`.plugin` bundle), Windows (`.dll`), and Linux (`.so`). CMake finds LibObs (`OBS::libobs` or pkg-config `libobs`) and FFmpeg (`libavcodec`, `libavutil`).

Set `OBS_DIR` or `CMAKE_PREFIX_PATH` to the prefix that contains `lib/cmake/libobs/libobsConfig.cmake` or, on macOS, `Frameworks/libobs.framework`. A stock OBS `.app` or Windows installer does not ship those headers; build OBS Studio (or install `libobs-dev` on Linux). Set `FFMPEG_ROOT` when pkg-config cannot see FFmpeg. It is a prefix with `include/libavcodec/avcodec.h` and the matching libraries.

The installed layout from `cmake --install` is:

| Platform | Binary | Data |
| --- | --- | --- |
| macOS | `iphone_obs_camera.plugin/Contents/MacOS/iphone_obs_camera` | `iphone_obs_camera.plugin/Contents/Resources/` |
| Windows and Linux | `iphone_obs_camera/bin/64bit/iphone_obs_camera.so` or `.dll` | `iphone_obs_camera/data/` |

That bundle or folder goes into the OBS plugin directory:

- macOS: `~/Library/Application Support/obs-studio/plugins/`
- Windows: `%PROGRAMDATA%\obs-studio\plugins\`
- Linux: `~/.config/obs-studio/plugins/`

Restart OBS. The source name is **iPhone OBS Camera**.

### macOS

Verified on an Apple silicon Mac with Xcode 27.2 and the OBS 33.0.3 release. You need:

- Xcode 26.5 or newer, which OBS 33 requires
- [Homebrew](https://brew.sh)
- OBS 33.0 or newer in `/Applications`, from [obsproject.com](https://obsproject.com/download) or `brew install --cask obs`

Run these from the root of this repository. The first block builds only the OBS library that the plugin links to, not the OBS app. It puts `obs-studio` and `obs-dev` next to this repository.

```bash
brew install cmake
git clone --recursive --branch 33.0.3 https://github.com/obsproject/obs-studio.git ../obs-studio
cmake -S ../obs-studio -B ../obs-studio/build -G Xcode \
  -DCMAKE_OSX_DEPLOYMENT_TARGET=13.0 \
  -DENABLE_FRONTEND=OFF \
  -DENABLE_PLUGINS=OFF
cmake --build ../obs-studio/build --config RelWithDebInfo --target obs-frontend-api
cmake --install ../obs-studio/build --config RelWithDebInfo --component Development --prefix ../obs-dev
```

Then build the plugin and install it for your user:

```bash
cmake -S plugin -B plugin/build \
  -DOBS_DIR="$(cd ../obs-dev && pwd)" \
  -DFFMPEG_ROOT="$(echo "$(cd .. && pwd)"/obs-studio/.deps/obs-deps-2*)"
cmake --build plugin/build
cmake --install plugin/build --prefix "$HOME/Library/Application Support/obs-studio/plugins"
```

Quit OBS and open it again. If macOS asks whether OBS may find devices on local networks, click **Allow**. The plugin cannot reach the phones without it. You can change it later in System Settings → Privacy & Security → Local Network.

- Do not leave out `--component Development`. Without it, CMake does not install the files that the plugin build needs.
- `FFMPEG_ROOT` points at the FFmpeg that OBS downloaded during its configure step. The plugin then uses the FFmpeg inside `OBS.app`, so it does not need Homebrew's.
- The build is for your Mac's own processor type only.
- OBS refuses a plugin that was built against a newer minor version than its own. For an older OBS, try its version in place of `33.0.3`. Only 33.0.3 has been tested.
- If you installed an earlier build of this plugin, delete the `iphone_obs_camera` folder (the one without `.plugin`) from the plugins directory. OBS ignores that layout on Apple silicon.

### Windows

These steps have not been run. Use the x64 Visual Studio 2022 generator. `OBS_DIR` is the OBS install prefix. `FFMPEG_ROOT` is the obs-deps (or vcpkg) prefix that contains `include/libavcodec` and `lib/avcodec.lib`.

```bat
cmake -S plugin -B plugin\build -G "Visual Studio 17 2022" -A x64 ^
  -DOBS_DIR=C:\obs-install -DFFMPEG_ROOT=C:\obs-deps
cmake --build plugin\build --config Release
cmake --install plugin\build --prefix C:\iphone-obs-plugin --config Release
```

The product is `iphone_obs_camera.dll`. The plugin links `ws2_32` and does not link NDI, SRT, or WebRTC.

### Linux

Verified on Ubuntu 24.04 with `libobs-dev` 30.0.2 and FFmpeg 6.1 (`libavcodec-dev`, `libavutil-dev`):

```bash
sudo apt-get install -y cmake pkg-config g++ libobs-dev libavcodec-dev libavutil-dev
CC=gcc CXX=g++ cmake -S plugin -B plugin/build
cmake --build plugin/build
```

That produces `plugin/build/iphone_obs_camera.so`. CMake also builds `iobs_protocol_test` in the same directory. If `c++` on the machine is Clang and CMake stops with `cannot find -lstdc++`, configure with `CXX=g++` as above. The link line is only `libobs`, `libavcodec`, and `libavutil`.

## Check the protocol

```bash
python3 protocol/test_roundtrip.py
```

The script compiles `protocol/test_roundtrip.c` with `protocol/framing.c` into a temp directory, packs a hello and one video message in Python, and checks that the C library emits the same bytes and parses them back. Hello extradata in that vector is an AVCDecoderConfigurationRecord; the test also checks the annex-B SPS/PPS conversion the plugin feeds to FFmpeg.

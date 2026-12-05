# GPU RGB Adder

An app for desktops, Android and iOS: open an image, choose numbers for
**R**, **G** and **B** (-255 to +255) with the sliders or fields, and a GPU
**compute shader** adds them to every pixel. Each channel is clamped to
0..255 and alpha is left alone. The result updates as you drag and can be
saved as PNG/JPEG.

The user interface is Qt Quick (QML) on every platform: images side by side on
a wide window, stacked on a phone. The GPU work uses each platform's native API:

| Platform | GPU API | Backend code | Shader |
|----------|---------|--------------|--------|
| Linux    | Vulkan 1.3  | `src/vulkan/vulkan_processor.cpp` | `shaders/add_rgb.comp` (GLSL → SPIR-V at build time) |
|          | OpenGL 4.3 (fallback) | `src/opengl/opengl_processor.cpp` | `shaders/add_rgb_gl.comp` (compiled at run time) |
| FreeBSD  | Vulkan 1.3, OpenGL 4.3 fallback | same as Linux | same as Linux |
| macOS    | Metal       | `src/metal/metal_processor.mm`    | `shaders/add_rgb.metal` (compiled at run time) |
| Windows  | Direct3D 12 | `src/d3d12/d3d12_processor.cpp`   | `shaders/add_rgb.hlsl` (compiled at run time) |
| Android  | Vulkan 1.3, OpenGL ES 3.1 fallback | same as Linux | same as Linux (the GL shader gets a GL ES `#version` line at run time) |
| iOS, iPadOS | Metal    | same as macOS | same as macOS |

CMake compiles the backends for the platform. All of them implement the small
`ImageProcessor` interface in `src/image_processor.h`, so the UI code is
identical everywhere. Shaders are embedded into the executable at build time
(`cmake/embed_file.cmake`), so the program needs no files next to it.

## Download

Ready-to-run packages are attached to each
[release](https://github.com/artyom-fedosov/rgb_adder/releases). The newest
build of `main` is also under [Actions](https://github.com/artyom-fedosov/rgb_adder/actions)
→ latest run → *Artifacts* (needs a GitHub login).

| Platform | File | How to start it |
|----------|------|-----------------|
| Linux x86-64 | `rgb_adder-linux-x86_64.AppImage` | `chmod +x rgb_adder-linux-x86_64.AppImage`, then run it. Needs glibc 2.39+ (e.g. Ubuntu 24.04, Fedora 40, Debian 13 or newer). |
| macOS 13+ (Apple Silicon and Intel) | `rgb_adder-macos.dmg` | Open the .dmg, drag *rgb_adder* to Applications. See *macOS first start* below. |
| Windows 10/11 x64 | `rgb_adder-windows-x64.zip` | Unzip, run `rgb_adder.exe`. Nothing to install. |
| FreeBSD amd64 | `rgb_adder-freebsd-amd64.tar.gz` | `pkg install qt6-base qt6-declarative vulkan-loader`, unpack, run `./rgb_adder`. See the README inside. |
| Android 9+ (arm64 phones, x86_64 emulators) | `rgb_adder-android.apk` | See *Android install* below. |
| iPhone / iPad | `rgb_adder-ios-unsigned.ipa` | Must be signed on install; see *iOS install* below. |

**macOS first start:** the app isn't notarized by Apple, so macOS says
*"Apple could not verify "rgb_adder" is free of malware"*. Click **Done**, then
open **System Settings → Privacy & Security**, scroll down and click
**Open Anyway**. Or in Terminal:
`xattr -dr com.apple.quarantine /Applications/rgb_adder.app`.
(Right-click → *Open* no longer works for this on macOS 15 and newer.)

**Windows first start:** SmartScreen may say *"Windows protected your PC"*:
click **More info → Run anyway**.

**Android install:** copy the APK to the phone and open it; Android asks you
to allow installing apps from that source (e.g. your file manager). Or with a
USB cable and developer mode: `adb install rgb_adder-android.apk`. Every CI
build is signed with a new throwaway key, so to install a newer build,
uninstall the old one first.

**iOS install:** the .ipa is not signed, and iOS only runs signed apps. A
sideloading tool signs it with **your own Apple ID** (a free one is enough)
while installing it:

- [AltStore](https://altstore.io) (classic, not *PAL*) or
  [SideStore](https://sidestore.io): install the tool on the iPhone once (with
  a Mac or PC), then open the .ipa with it;
- or [Sideloadly](https://sideloadly.io) on a Mac or PC, with the iPhone
  connected by cable.

With a free Apple ID the signature lasts **7 days** (AltStore/SideStore can
refresh it), and at most 3 such apps can be installed. iOS 16+ also asks you
to enable **Settings → Privacy & Security → Developer Mode** once. The EU's
alternative app marketplaces (e.g. AltStore PAL) and web distribution don't
help here: they only accept apps that the developer has signed with a paid
Apple Developer account and Apple has notarized.

To publish a new release: `git tag v1.0.0 && git push origin v1.0.0`.
The workflow builds all six packages and attaches them to the release.

## Which backend is used (Linux, FreeBSD, Android)

At startup `createImageProcessor()` (`src/image_processor.cpp`) tries the
backends in order, Vulkan first, and uses OpenGL when:

- the Vulkan loader (`libvulkan.so.1`) isn't installed. The app doesn't link
  against it but loads it at run time (`src/vulkan/vulkan_loader.cpp`), so it
  still starts without it;
- there is no Vulkan driver, or no device supports Vulkan 1.3;
- Vulkan only has a CPU implementation (llvmpipe) but OpenGL reaches a real
  GPU. A CPU backend is used only when nothing better works.

On Android the fallback is OpenGL ES 3.1, which almost every phone has;
Vulkan 1.3 is on newer phones (roughly Android 13+ with a recent GPU driver).

The bottom-right corner of the window shows the result; click/tap it to see
why (the same text is printed to the terminal, lines starting with `[gpu]`).
To force a backend, e.g. to try the OpenGL path on a machine with working Vulkan:

```sh
RGB_ADDER_BACKEND=opengl ./build/rgb_adder     # or: vulkan
./build/rgb_adder --backend=opengl             # the same
RGB_ADDER_GLES=1 RGB_ADDER_BACKEND=opengl ./build/rgb_adder   # the Android code path (OpenGL ES) on a PC
```

To leave a backend out of the build: `-DRGB_ADDER_VULKAN=OFF` or
`-DRGB_ADDER_OPENGL=OFF`. If CMake can't find the Vulkan headers or `glslc`,
it builds with OpenGL only and prints a warning.

## Build and run

Debug builds (the default) turn on the API's validation/debug layer and check
every GPU result against a CPU loop. Add `-DCMAKE_BUILD_TYPE=Release` for a
faster build without those checks.

### Linux

```sh
# Fedora:        sudo dnf install cmake gcc-c++ qt6-qtbase-devel qt6-qtdeclarative-devel vulkan-headers glslc vulkan-validation-layers
# Debian/Ubuntu: sudo apt install cmake g++ qt6-base-dev libqt6opengl6-dev libgl-dev libvulkan-dev glslc vulkan-validationlayers \
#                  qt6-declarative-dev qt6-declarative-dev-tools qml6-module-qtquick-controls qml6-module-qtquick-dialogs \
#                  qml6-module-qtquick-layouts qml6-module-qtquick-window qml6-module-qtqml-workerscript qml6-module-qt-labs-folderlistmodel
cmake -S . -B build
cmake --build build
./build/rgb_adder [photo.jpg]
```

### FreeBSD

```sh
sudo pkg install cmake qt6-base qt6-declarative vulkan-headers vulkan-loader shaderc vulkan-validation-layers
cmake -S . -B build
cmake --build build
./build/rgb_adder [photo.jpg]
```
For the GPU drivers (Vulkan and OpenGL): Mesa (`mesa-dri`, plus `drm-kmod`
for AMD/Intel GPUs) or NVIDIA's `nvidia-driver`. Check them with
`vulkaninfo --summary` (`pkg install vulkan-tools`) and
`glxinfo -B` (`pkg install mesa-demos`). Without a Vulkan driver the app uses
OpenGL.

### macOS

```sh
xcode-select --install          # compilers + Metal framework (full Xcode not needed)
brew install cmake qt
cmake -S . -B build -DCMAKE_PREFIX_PATH="$(brew --prefix qt)"
cmake --build build
open build/rgb_adder.app        # or: ./build/rgb_adder.app/Contents/MacOS/rgb_adder photo.jpg
```
To give the `.app` to someone else, bundle Qt into it: `macdeployqt build/rgb_adder.app -qmldir=src/qml`.

### Windows

Install Visual Studio 2022 (workload "Desktop development with C++"), CMake,
and Qt 6 for MSVC (Qt Online Installer, e.g. to `C:\Qt\6.8.3\msvc2022_64`).
In a "Developer PowerShell for VS 2022":

```powershell
cmake -S . -B build -DCMAKE_PREFIX_PATH=C:\Qt\6.8.3\msvc2022_64
cmake --build build --config Debug
C:\Qt\6.8.3\msvc2022_64\bin\windeployqt.exe --qmldir src\qml build\Debug\rgb_adder.exe   # copies Qt DLLs + QML next to the .exe
.\build\Debug\rgb_adder.exe
```
Direct3D 12 and its shader compiler come with Windows 10/11; nothing else to
install. Without a suitable GPU the app uses WARP, Microsoft's CPU
implementation of D3D12. For the D3D12 debug layer (debug builds), enable
*Settings → System → Optional features → Graphics Tools*; its messages are
printed to the console as `[d3d12 debug]`. Without it the app just runs
without the layer.

### Android

Install Android Studio (for the SDK, and `adb`), then in its SDK Manager the
NDK 26.1.10909125. With the Qt Online Installer install Qt 6.8 for Android
(arm64-v8a, plus x86_64 for the emulator) and Qt 6.8 for desktop (its tools
are used during the build). Then:

```sh
QT=~/Qt/6.8.3
$QT/android_arm64_v8a/bin/qt-cmake -S . -B build-android -DQT_HOST_PATH=$QT/gcc_64 \
    -DANDROID_SDK_ROOT=~/Android/Sdk -DANDROID_NDK_ROOT=~/Android/Sdk/ndk/26.1.10909125
cmake --build build-android --target apk
adb install build-android/android-build-rgb_adder/build/outputs/apk/debug/*.apk
```
(Or open `CMakeLists.txt` in Qt Creator, choose the Android kit and press Run.)
Debug builds are signed with the SDK's debug key, so they install directly.
Messages the app prints (`[gpu]`, `[gl debug]`, QML warnings) are in
`adb logcat`.

### iOS

Needs a Mac with Xcode, and Qt 6.11 for iOS plus Qt 6.11 for macOS (Qt Online
Installer; add *Qt Image Formats* for HEIC photos). Then:

```sh
QT=~/Qt/6.11.0
$QT/ios/bin/qt-cmake -S . -B build-ios -G Xcode -DQT_HOST_PATH=$QT/macos
open build-ios/rgb_adder.xcodeproj
```
In Xcode choose your iPhone, set *Signing & Capabilities → Team* to your
Apple ID, and press Run. Qt's iOS Simulator libraries are x86_64 only, so on
Apple Silicon the simulator must run under Rosetta (see Qt's iOS docs).

### Self-test

`rgb_adder_selftest` runs the shader through the backend the app would pick
(or the one `RGB_ADDER_BACKEND` names) on generated images of several sizes,
and compares every byte with a CPU calculation:

```sh
./build/rgb_adder_selftest                          # or: cd build && ctest
RGB_ADDER_BACKEND=opengl ./build/rgb_adder_selftest
```

CI runs it on every platform. The CI machines have no GPU, so it tests the
real backends on CPU implementations: Vulkan on Mesa's lavapipe, OpenGL and
OpenGL ES on llvmpipe, Direct3D 12 on WARP, Metal on the macOS runner's
virtual GPU, on Android Vulkan and OpenGL ES on the emulator's SwiftShader,
and Metal in the iOS Simulator (`packaging/ios-simulator-test.sh`).

The app has the same test built in, which is how it runs on Android
(`packaging/android-test.sh`), plus a check of the user interface:

```sh
./build/rgb_adder --selftest --backend=opengl
QT_QPA_PLATFORM=offscreen ./build/rgb_adder --check-ui               # fails on QML warnings
QT_QPA_PLATFORM=offscreen ./build/rgb_adder --check-ui --size=400x800 \
    --offsets=50,0,-50 --screenshot=phone.png photo.jpg              # look at the phone layout
```

### All six at once: GitHub Actions

`.github/workflows/build.yml` builds, tests (see [Self-test](#self-test)) and
packages the app on Linux, FreeBSD (in a VM), macOS, Windows, Android and iOS
(with test runs in the Android emulator and the iOS Simulator) on every push
(see [Download](#download)).
The packaging steps there are also the recipe for doing it by hand:
`linuxdeploy` (AppImage), `macdeployqt` + `codesign` + `hdiutil` (.dmg),
`windeployqt` (Windows), `qt-cmake` + `apksigner` (Android), `qt-cmake -G Xcode` +
`xcodebuild` (iOS).

## How the code is split

| File | Role |
|------|------|
| `src/image_processor.h` | The interface every GPU backend implements: `setImage()`, `apply()`. |
| `src/image_processor.cpp` | Picks the backend at run time (fallback logic). |
| `src/vulkan/`, `src/opengl/`, `src/metal/`, `src/d3d12/` | One backend each. No Qt in them, except that the OpenGL one uses Qt to create its context. |
| `src/vulkan/vulkan_loader.*` | Loads `libvulkan` and every Vulkan function at run time. |
| `shaders/add_rgb*` | The same shader in Vulkan GLSL, OpenGL (ES) GLSL, Metal Shading Language and HLSL. |
| `src/qml/Main.qml` | The user interface: buttons, sliders and fields, before/after images. |
| `src/app_controller.*` | What the QML window talks to: the values, open/save, status; runs the GPU backend. Also serves the images to QML. |
| `src/main.cpp` | Command-line options, creates the backend (`createImageProcessor()`) and loads the QML window. |
| `src/selftest.*` | GPU self-test (see [Self-test](#self-test)), used by `rgb_adder_selftest` and `rgb_adder --selftest`. |
| `packaging/android-test.sh` | Runs the self-test and UI check in an Android emulator or on a phone. |
| `cmake/embed_file.cmake` | Turns a shader file into a C++ byte array. |

## Vulkan vs Direct3D 12 vs Metal vs OpenGL

The four backends do the same work in the same order, so they're easy to
compare side by side. Vulkan and Direct3D 12 are both *explicit* APIs and map
almost one to one; Metal and OpenGL do much more for you:

| Step | Vulkan | Direct3D 12 | Metal | OpenGL |
|------|--------|-------------|-------|--------|
| Get the GPU | instance → physical device → logical device | DXGI factory → adapter → `D3D12CreateDevice` | `MTLCreateSystemDefaultDevice()` | a context, made current on the thread |
| Record work | command pool + command buffer | command allocator + command list | command buffer + encoders | calls run immediately |
| Shader interface | descriptor set layout + pipeline layout | root signature | indices in the shader | uniform locations, image units |
| Shader | SPIR-V → pipeline | DXBC (HLSL) → pipeline state | MSL source → pipeline state | GLSL source → program |
| Bind resources | descriptor pool + set | descriptor heap + table | `setTexture:atIndex:` | `glBindImageTexture` |
| Small parameters | push constants | root constants | `setBytes:` | `glUniform4i` |
| Memory | you pick memory types and allocate | heap type per resource (DEFAULT, UPLOAD, READBACK) | storage mode per resource | driver |
| Upload | staging buffer + copy | upload buffer + copy (rows padded to 256 bytes) | staging buffer + blit | `glTexSubImage2D` |
| Ordering / sync | **you**: barriers + image layouts | **you**: resource-state barriers | automatic | automatic, except `glMemoryBarrier` after image stores |
| Wait for the GPU | fence | fence + Windows event | `waitUntilCompleted` | `glGetTexImage` blocks |
| Validation | validation layer | debug layer | Metal API validation (Xcode) | debug context |
| Lines of backend code | ~530 + ~170 loader | ~510 | ~175 | ~375 (GL and GL ES) |

Explicit APIs make you state everything, so the driver has less guessing to
do. Metal and OpenGL track resource usage themselves and insert the waits.
OpenGL's one exception is a good small example of why barriers exist: writes
made with `imageStore()` aren't tracked, so `glMemoryBarrier()` must announce
who reads them next.

## What happens on the GPU (Vulkan backend)

**Once, at startup** (`VulkanImageProcessor` constructor):
instance → physical device → logical device + queue → descriptor set layout →
pipeline layout → compute pipeline → descriptor pool/set → command pool/buffer + fence.

**When you open an image** (`setImage`):

1. Create two `VkImage`s (`src` = original, `dst` = result) in `DEVICE_LOCAL`
   memory, plus a CPU-visible **staging buffer**. GPU images use an
   "optimal" tiling the CPU can't write directly, so pixels go through the buffer.
2. Point the descriptor set at the two image views (shader bindings 0 and 1).
3. Record and submit: barrier `UNDEFINED → TRANSFER_DST`, copy buffer → `src`,
   barrier `TRANSFER_DST → GENERAL`.

**Every time a number changes** (`apply`):

1. Barrier `dst`: `UNDEFINED → GENERAL` (old contents don't matter).
2. Bind pipeline + descriptor set, **push constants** = (R, G, B, 0),
   `vkCmdDispatch(ceil(w/16), ceil(h/16))`.
3. Barrier `dst`: `GENERAL → TRANSFER_SRC`, copy `dst` → staging buffer.
4. Buffer barrier so the CPU (host) can read it. Submit, wait on the fence, `memcpy` out.

The original is uploaded only once. Changing the numbers only costs a dispatch
plus a copy back.

### Barriers and layouts, the hardest new idea here

The GPU runs commands in parallel and caches memory, so you must say
"*this* must finish and be visible before *that* starts". A pipeline barrier
says it, using stages (COPY, COMPUTE_SHADER, HOST) and access types (write, read).
Image barriers also change the image's **layout**, the internal arrangement the
GPU wants for that use (`TRANSFER_DST_OPTIMAL`, `GENERAL` for storage images,
`TRANSFER_SRC_OPTIMAL`). The code uses `vkCmdPipelineBarrier2` from
Vulkan 1.3's *synchronization2*, which puts stage and access side by side.

To have the validation layer check your barriers too:
```sh
VK_KHRONOS_VALIDATION_VALIDATE_SYNC=true ./build/rgb_adder
```

### Other things worth noticing

- **`rgba8ui` format**: the shader sees pixels as integers 0..255, not floats
  0.0..1.0, so `+ 30` is exact integer math.
- **Bounds check in the shader**: workgroups are 16×16, so a 333-pixel-wide
  image launches 336 threads per row; the extra 3 return early.
- **Timestamp queries**: `vkCmdWriteTimestamp2` before and after the dispatch
  measures shader-only time ("shader … ms" in the status line), separate from
  the copies and the CPU side ("total").
- **Device choice**: real GPUs are preferred over CPU implementations such as
  Mesa's **llvmpipe**. If llvmpipe is the only Vulkan device, timings are CPU
  timings, and the app tries OpenGL first (see "Which backend is used").

## Ideas to extend it

1. **Brightness/contrast or a color matrix**: change the three shaders and the
   parameter struct in each backend.
2. **Blur filter**: each thread reads neighboring pixels. Then try loading
   tiles into `shared` memory, as in the `rgb_sum` project.
3. **Show a histogram**: a second compute shader using `atomicAdd` into a buffer.
4. **Draw with Vulkan instead of Qt**: create a swapchain and render the `dst`
   image with a graphics pipeline (vertex + fragment shader). Qt's
   `QVulkanWindow` can create the surface for you. This is the next big step:
   the graphics half of Vulkan.
5. **Compare Vulkan and D3D12 side by side**: `vulkan_processor.cpp` and
   `d3d12_processor.cpp` do the same steps in the same order; the comment at
   the top of the D3D12 file lists which object corresponds to which.

## License

MIT. See [LICENSE](LICENSE).

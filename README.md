# GPU RGB Adder

A desktop app: open an image, type numbers into the **R**, **G** and **B**
fields (-255 to +255), and a GPU **compute shader** adds them to every pixel.
Each channel is clamped to 0..255 and alpha is left alone. The result updates
as you type and can be saved as PNG/JPEG.

The GUI is Qt 6 on every platform. The GPU work uses each platform's native API:

| Platform | GPU API | Backend code | Shader |
|----------|---------|--------------|--------|
| Linux    | Vulkan 1.3  | `src/vulkan/vulkan_processor.cpp` | `shaders/add_rgb.comp` (GLSL → SPIR-V at build time) |
|          | OpenGL 4.3 (fallback) | `src/opengl/opengl_processor.cpp` | `shaders/add_rgb_gl.comp` (compiled at run time) |
| FreeBSD  | Vulkan 1.3, OpenGL 4.3 fallback | same as Linux | same as Linux |
| macOS    | Metal       | `src/metal/metal_processor.mm`    | `shaders/add_rgb.metal` (compiled at run time) |
| Windows  | Direct3D 11 | `src/d3d11/d3d11_processor.cpp`   | `shaders/add_rgb.hlsl` (compiled at run time) |

CMake compiles the backends for the platform. All of them implement the small
`ImageProcessor` interface in `src/image_processor.h`, so the GUI code is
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
| FreeBSD amd64 | `rgb_adder-freebsd-amd64.tar.gz` | `pkg install qt6-base vulkan-loader`, unpack, run `./rgb_adder`. See the README inside. |

**macOS first start:** the app isn't notarized by Apple, so macOS says
*"Apple could not verify "rgb_adder" is free of malware"*. Click **Done**, then
open **System Settings → Privacy & Security**, scroll down and click
**Open Anyway**. Or in Terminal:
`xattr -dr com.apple.quarantine /Applications/rgb_adder.app`.
(Right-click → *Open* no longer works for this on macOS 15 and newer.)

**Windows first start:** SmartScreen may say *"Windows protected your PC"*:
click **More info → Run anyway**.

To publish a new release: `git tag v1.0.0 && git push origin v1.0.0`.
The workflow builds all four packages and attaches them to the release.

## Which backend is used (Linux, FreeBSD)

At startup `createImageProcessor()` (`src/image_processor.cpp`) tries the
backends in order, Vulkan first, and uses OpenGL when:

- the Vulkan loader (`libvulkan.so.1`) isn't installed. The app doesn't link
  against it but loads it at run time (`src/vulkan/vulkan_loader.cpp`), so it
  still starts without it;
- there is no Vulkan driver, or no device supports Vulkan 1.3;
- Vulkan only has a CPU implementation (llvmpipe) but OpenGL reaches a real
  GPU. A CPU backend is used only when nothing better works.

The status bar shows the result, and its tooltip explains the choice (the same
text is printed to the terminal, lines starting with `[gpu]`). To force a
backend, e.g. to try the OpenGL path on a machine with working Vulkan:

```sh
RGB_ADDER_BACKEND=opengl ./build/rgb_adder     # or: vulkan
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
# Fedora:        sudo dnf install cmake gcc-c++ qt6-qtbase-devel vulkan-headers glslc vulkan-validation-layers
# Debian/Ubuntu: sudo apt install cmake g++ qt6-base-dev libqt6opengl6-dev libgl-dev libvulkan-dev glslc vulkan-validationlayers
cmake -S . -B build
cmake --build build
./build/rgb_adder [photo.jpg]
```

### FreeBSD

```sh
sudo pkg install cmake qt6-base vulkan-headers vulkan-loader shaderc vulkan-validation-layers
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
To give the `.app` to someone else, bundle Qt into it: `macdeployqt build/rgb_adder.app`.

### Windows

Install Visual Studio 2022 (workload "Desktop development with C++"), CMake,
and Qt 6 for MSVC (Qt Online Installer, e.g. to `C:\Qt\6.8.3\msvc2022_64`).
In a "Developer PowerShell for VS 2022":

```powershell
cmake -S . -B build -DCMAKE_PREFIX_PATH=C:\Qt\6.8.3\msvc2022_64
cmake --build build --config Debug
C:\Qt\6.8.3\msvc2022_64\bin\windeployqt.exe build\Debug\rgb_adder.exe   # copies Qt DLLs next to the .exe
.\build\Debug\rgb_adder.exe
```
Direct3D 11 and its shader compiler come with Windows; nothing else to install.
For the D3D debug layer (debug builds), enable *Settings → System → Optional
features → Graphics Tools*. Without it the app just runs without the layer.

### All four at once: GitHub Actions

`.github/workflows/build.yml` builds and packages the app on Linux, FreeBSD
(in a VM), macOS and Windows on every push (see [Download](#download)).
The packaging steps there are also the recipe for doing it by hand:
`linuxdeploy` (AppImage), `macdeployqt` + `codesign` + `hdiutil` (.dmg),
`windeployqt` (Windows).

## How the code is split

| File | Role |
|------|------|
| `src/image_processor.h` | The interface every GPU backend implements: `setImage()`, `apply()`. |
| `src/image_processor.cpp` | Picks the backend at run time (fallback logic). |
| `src/vulkan/`, `src/opengl/`, `src/metal/`, `src/d3d11/` | One backend each. No Qt in them, except that the OpenGL one uses Qt to create its context. |
| `src/vulkan/vulkan_loader.*` | Loads `libvulkan` and every Vulkan function at run time. |
| `shaders/add_rgb*` | The same shader in Vulkan GLSL, OpenGL GLSL, Metal Shading Language and HLSL. |
| `src/mainwindow.*` | Qt window: buttons, input fields, before/after views. |
| `src/main.cpp` | Creates the backend (`createImageProcessor()`) and the window. |
| `cmake/embed_file.cmake` | Turns a shader file into a C++ byte array. |

## Vulkan vs OpenGL vs Metal vs Direct3D 11

The four backends do the same work in the same order, so they're easy to
compare side by side. The big difference is how much the API does for you:

| Step | Vulkan | OpenGL | Metal | Direct3D 11 |
|------|--------|--------|-------|-------------|
| Get the GPU | instance → physical device → logical device | a context, made current on the thread | `MTLCreateSystemDefaultDevice()` | `D3D11CreateDevice()` |
| Shader | SPIR-V, pipeline + layouts | GLSL source → program | `newLibraryWithSource` → pipeline state | `D3DCompile` → compute shader |
| Bind resources | descriptor set layout, pool, set | `glBindImageTexture` | `setTexture:atIndex:` | `CSSetShaderResources`, `CSSetUnorderedAccessViews` |
| Small parameters | push constants | `glUniform4i` | `setBytes:` | constant buffer |
| Memory | you pick memory types and allocate | driver | storage mode per resource | usage flag per resource |
| Upload | staging buffer + copy + 2 barriers | `glTexSubImage2D` | staging buffer + blit | initial data at creation |
| Ordering / sync | **you** write barriers + layouts | automatic, except `glMemoryBarrier` after image stores | automatic | automatic |
| Wait for the GPU | fence | `glGetTexImage` blocks | `waitUntilCompleted` | `Map()` blocks |
| Lines of backend code | ~530 + ~170 loader | ~270 | ~175 | ~265 |

Vulkan (and Direct3D 12, Metal's lower-level options) makes you state
everything, so the driver has less guessing to do. OpenGL, Metal and D3D11
track resource usage themselves and insert the waits. OpenGL's one exception
is a good small example of why barriers exist: writes made with `imageStore()`
aren't tracked, so `glMemoryBarrier()` must announce who reads them next.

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
  measures shader-only time ("shader: … ms" in the status bar), separate from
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
5. **A Direct3D 12 backend** next to the D3D11 one: D3D12 is explicit like
   Vulkan (command lists, descriptor heaps, resource barriers, fences), so
   it maps almost line by line onto `vulkan_processor.cpp`.

## License

MIT. See [LICENSE](LICENSE).

GPU RGB Adder for FreeBSD (amd64)

1. Install the run-time dependencies:

       pkg install qt6-base qt6-declarative vulkan-loader

   (vulkan-loader is optional: without it the app uses OpenGL.)

   GPU drivers: Mesa (mesa-dri, plus drm-kmod for AMD/Intel GPUs)
   or NVIDIA's nvidia-driver.

2. Run it:

       ./rgb_adder [image]

Built on the FreeBSD release named in the archive; use the same major
version (e.g. 14.x) to run it.

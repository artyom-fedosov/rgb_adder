## Download and run

| Platform | File | How to start it |
|----------|------|-----------------|
| Linux x86-64 | `rgb_adder-linux-x86_64.AppImage` | `chmod +x rgb_adder-linux-x86_64.AppImage`, then run it. Needs glibc 2.39+ (Ubuntu 24.04, Fedora 40, Debian 13 or newer). |
| macOS 13+ (Apple Silicon and Intel) | `rgb_adder-macos.dmg` | Drag *rgb_adder* to Applications. See below for the first start. |
| Windows 10/11 x64 | `rgb_adder-windows-x64.zip` | Unzip, run `rgb_adder.exe`. |
| FreeBSD amd64 | `rgb_adder-freebsd-amd64.tar.gz` | `pkg install qt6-base qt6-declarative vulkan-loader`, unpack, run `./rgb_adder`. |
| iPhone / iPad | `rgb_adder-ios-unsigned.ipa` | Unsigned: install it with AltStore (classic) / SideStore on the phone or Sideloadly on a computer, which sign it with your own Apple ID (free ID: re-sign every 7 days). Enable *Settings → Privacy & Security → Developer Mode* once. |
| Android 9+ (arm64) | `rgb_adder-android.apk` | Open it on the phone and allow installing from that source, or `adb install rgb_adder-android.apk`. Uninstall an older build first (each build has its own signing key). |

**Android is experimental.** It has only been tested in the Android emulator
on a machine without a GPU: there the GPU self-test passes (Vulkan), but the
window is drawn incorrectly (missing images, stray shapes). It is not yet
known whether that comes from the emulator's GPU emulation or from the app,
and it hasn't been tried on a real phone yet. OpenGL ES (the fallback for
phones without Vulkan 1.3) could not be tested in the emulator at all.

**macOS first start:** the app isn't notarized by Apple, so macOS says
*"Apple could not verify "rgb_adder" is free of malware"*. Click **Done**, then
open **System Settings → Privacy & Security**, scroll down and click
**Open Anyway**. Or in Terminal:

    xattr -dr com.apple.quarantine /Applications/rgb_adder.app

**Windows first start:** SmartScreen may say *"Windows protected your PC"*:
click **More info → Run anyway**.


## Download and run

| Platform | File | How to start it |
|----------|------|-----------------|
| Linux x86-64 | `rgb_adder-linux-x86_64.AppImage` | `chmod +x rgb_adder-linux-x86_64.AppImage`, then run it. Needs glibc 2.39+ (Ubuntu 24.04, Fedora 40, Debian 13 or newer). |
| macOS 13+ (Apple Silicon and Intel) | `rgb_adder-macos.dmg` | Drag *rgb_adder* to Applications. See below for the first start. |
| Windows 10/11 x64 | `rgb_adder-windows-x64.zip` | Unzip, run `rgb_adder.exe`. |
| FreeBSD amd64 | `rgb_adder-freebsd-amd64.tar.gz` | `pkg install qt6-base qt6-declarative vulkan-loader`, unpack, run `./rgb_adder`. |
| Android 9+ (arm64) | `rgb_adder-android.apk` | Open it on the phone and allow installing from that source, or `adb install rgb_adder-android.apk`. Uninstall an older build first (each build has its own signing key). |

**macOS first start:** the app isn't notarized by Apple, so macOS says
*"Apple could not verify "rgb_adder" is free of malware"*. Click **Done**, then
open **System Settings → Privacy & Security**, scroll down and click
**Open Anyway**. Or in Terminal:

    xattr -dr com.apple.quarantine /Applications/rgb_adder.app

**Windows first start:** SmartScreen may say *"Windows protected your PC"*:
click **More info → Run anyway**.


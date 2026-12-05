#!/bin/bash
# Tests the APK on a connected Android device or emulator (CI runs it in the
# Android emulator, see .github/workflows/build.yml):
#   1. the GPU self-test inside the app, with each backend;
#   2. the QML user interface (no QML warnings);
#   3. screenshots of the app with an image open: android-screenshot-auto.png
#      (backend chosen automatically), android-screenshot-vulkan.png, and
#      android-screenshot-software-ui.png (window drawn on the CPU, to tell
#      the emulator's GPU emulation apart from problems in the app).
#
# Usage: packaging/android-test.sh rgb_adder-android.apk
#
# Android apps have no console: the app writes its results to logcat as
# "RGBTEST <line>", and arguments reach it through the "applicationArguments"
# intent extra, which Qt's Android launcher passes on to main().

apk=$1
pkg=org.example.rgb_adder
failed=0

adb install -r "$apk" || exit 1
activity=$(adb shell cmd package resolve-activity --brief "$pkg" | tail -n 1 | tr -d '\r')
echo "Activity: $activity"

# run_app "<arguments>": start the app, wait for "RGBTEST exit code N",
# print its RGBTEST lines, and set $code (empty if it never finished).
run_app() {
    adb logcat -c
    adb shell "am start -W -n $activity -e applicationArguments '$1'" > /dev/null
    finished=no
    for _ in $(seq 1 90); do
        if adb logcat -d | grep -q "RGBTEST exit code"; then finished=yes; break; fi
        sleep 1
    done
    if [ $finished = no ]; then
        # Hung: show where each thread of the app is stuck.
        pid=$(adb shell pidof "$pkg" | tr -d '\r')
        echo "--- app did not finish; native stacks of process ${pid:-?}:"
        [ -n "$pid" ] && adb shell debuggerd -b "$pid" | grep -E '^"|#0[0-9] ' | head -n 150
        echo "--- app's own log:"
        [ -n "$pid" ] && adb logcat -d --pid="$pid" | tail -n 60
    fi
    adb logcat -d | grep "RGBTEST" | sed 's/.*RGBTEST //'
    code=$(adb logcat -d | grep -o "RGBTEST exit code [0-9]*" | grep -o "[0-9]*$" | tail -n 1)
    adb logcat -d | grep -E "qml|QML" | grep -iE "warning|error" | head -n 20
    adb shell am force-stop "$pkg"
}

check() {  # check <name> <skip allowed>
    if [ "$code" = "0" ]; then echo "--> $1: OK"
    elif [ "$code" = "77" ] && [ "$2" = "yes" ]; then
        echo "::warning::$1: not available on this emulator (skipped)"
    else
        echo "::error::$1 failed (exit code '${code:-none: crashed or hung}')"
        adb logcat -d | tail -n 60
        failed=1
    fi
}

for backend in "" vulkan opengl; do
    echo "=== GPU self-test ${backend:-(automatic choice)}"
    run_app "--selftest${backend:+ --backend=$backend}"
    check "self-test ${backend:-auto}" yes
done

echo "=== User interface"
run_app "--check-ui"
check "UI check" no

echo "=== Screenshots"
# A test image the app can read (files in /data/local/tmp are readable by apps).
python3 - <<'PY'
W, H = 800, 500
with open("test.ppm", "wb") as f:
    f.write(b"P6 %d %d 255\n" % (W, H))
    f.write(bytes(v for y in range(H) for x in range(W) for v in (x * 255 // W, y * 255 // H, 128)))
PY
adb push test.ppm /data/local/tmp/test.ppm > /dev/null
adb shell chmod 644 /data/local/tmp/test.ppm
for variant in auto vulkan software-ui; do
    args="--offsets=120,-80,0 /data/local/tmp/test.ppm"
    [ $variant = vulkan ] && args="--backend=vulkan $args"
    [ $variant = software-ui ] && args="--software-ui $args"
    adb shell "am start -W -n $activity -e applicationArguments '$args'" > /dev/null
    sleep 8
    adb exec-out screencap -p > android-screenshot-$variant.png
    adb shell am force-stop "$pkg"
done
ls -l android-screenshot-*.png

exit $failed

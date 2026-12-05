#!/bin/bash
# Tests the iOS app in the iOS Simulator (CI runs it, see
# .github/workflows/build.yml):
#   1. the GPU self-test inside the app (Metal);
#   2. the QML user interface (no QML warnings);
#   3. a screenshot with an image open (ios-screenshot.png).
#
# Usage: packaging/ios-simulator-test.sh path/to/rgb_adder.app
#
# `simctl launch --console` passes arguments to the app and shows its output.

app=$1
bundle=org.example.rgbadder
failed=0

# Run a command, but give up after $1 seconds (macOS has no `timeout`).
with_timeout() { local t=$1; shift; perl -e 'alarm shift; exec @ARGV' "$t" "$@"; }

# The newest available iPhone simulator.
udid=$(xcrun simctl list devices available -j | python3 -c '
import json, sys
devices = json.load(sys.stdin)["devices"]
phones = [(rt, d) for rt, ds in devices.items() if "iOS" in rt for d in ds if "iPhone" in d["name"]]
rt, d = sorted(phones, key=lambda p: p[0])[-1]
print(d["udid"]); print(rt, d["name"], file=sys.stderr)')
[ -n "$udid" ] || { echo "::error::No iPhone simulator found"; exit 1; }
xcrun simctl boot "$udid"
xcrun simctl bootstatus "$udid" -b > /dev/null
xcrun simctl install "$udid" "$app" || exit 1

run_app() {  # run_app <args...>: run to the end, print output, set $code
    out=$(with_timeout 180 xcrun simctl launch --console-pty --terminate-running-process "$udid" "$bundle" "$@" 2>&1)
    echo "$out"
    code=$(echo "$out" | grep -o "exit code [0-9]*" | grep -o "[0-9]*$" | tail -n 1)
}
check() {  # check <name> <skip allowed>
    if [ "$code" = "0" ]; then echo "--> $1: OK"
    elif [ "$code" = "77" ] && [ "$2" = "yes" ]; then echo "::warning::$1: no Metal device in the simulator (skipped)"
    else echo "::error::$1 failed (exit code '${code:-none: crashed or hung}')"; failed=1
    fi
}

echo "=== GPU self-test"
run_app --selftest
check "self-test" yes

echo "=== User interface"
run_app --check-ui
check "UI check" no

echo "=== Screenshot"
python3 - <<'PY'
W, H = 800, 500
with open("test.ppm", "wb") as f:
    f.write(b"P6 %d %d 255\n" % (W, H))
    f.write(bytes(v for y in range(H) for x in range(W) for v in (x * 255 // W, y * 255 // H, 128)))
PY
data=$(xcrun simctl get_app_container "$udid" "$bundle" data)
mkdir -p "$data/Documents" && cp test.ppm "$data/Documents/"
xcrun simctl launch --terminate-running-process "$udid" "$bundle" \
    --offsets=120,-80,0 "$data/Documents/test.ppm"
sleep 10
xcrun simctl io "$udid" screenshot ios-screenshot.png
xcrun simctl terminate "$udid" "$bundle"

exit $failed

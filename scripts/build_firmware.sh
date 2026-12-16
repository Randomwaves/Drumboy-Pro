#!/bin/sh
set -eu

repo=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
app="$repo/02 Software/Drumboy-Pro-App-H723"
build="$repo/build/firmware"

# A complete Arm GNU distribution can be unpacked here without an administrator install.
# Prefer it when present; otherwise use a complete arm-none-eabi toolchain from PATH.
if [ -x "$repo/build/toolchain-pkg/Payload/bin/arm-none-eabi-gcc" ]; then
  PATH="$repo/build/toolchain-pkg/Payload/bin:$PATH"
  export PATH
fi

cmake --fresh -S "$app" -B "$build" -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE="$repo/cmake/arm-none-eabi.cmake" \
  -DCMAKE_BUILD_TYPE=Release
cmake --build "$build"

builder="$build/firmware-builder"
c++ -std=c++17 -O2 "$repo/02 Software/Firmware/Drumboy-Pro-Firmware-Builder.cpp" -o "$builder"
package_info=$("$builder" --package-info)
read -r revision filename version <<EOF
$package_info
EOF
package="$repo/build/package/$revision"
mkdir -p "$package"
cp "$build/Drumboy-Pro-App-H723.bin" "$package/Drumboy-Pro-App-H723.bin"
(cd "$package" && "$builder")
python3 "$repo/scripts/verify_firmware.py" \
  "$package/$filename" --version "$version" \
  --application "$package/Drumboy-Pro-App-H723.bin"

cmake -S "$repo/tests" -B "$repo/build/host-tests" -G Ninja
cmake --build "$repo/build/host-tests"
ctest --test-dir "$repo/build/host-tests" --output-on-failure

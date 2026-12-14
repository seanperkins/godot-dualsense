#!/usr/bin/env bash
set -euo pipefail

cd "$(dirname "${BASH_SOURCE[0]}")/.."
root="$PWD"
dependency="$root/third_party/godot-cpp"
godot_cpp_sha=fbbf9ec4efd8f1055d00edb8d926eef8ba4c2cce
test_hooks="${DUALSENSE_ENABLE_TEST_HOOKS:-OFF}"
case "$test_hooks" in
    ON|OFF) ;;
    *) printf 'DUALSENSE_ENABLE_TEST_HOOKS must be ON or OFF.\n' >&2; exit 1 ;;
esac

if [[ ! -f "$root/CMakeLists.txt" ]]; then
    printf 'Missing CMakeLists.txt. Build from the complete source checkout.\n' >&2
    exit 1
fi

case "$(uname -s)" in
    Darwin)
        library=libgodot_dualsense.macos.dylib
        platform_args=(-DCMAKE_OSX_ARCHITECTURES='arm64;x86_64' -DCMAKE_OSX_DEPLOYMENT_TARGET=12.3)
        ;;
    Linux)
        library=libgodot_dualsense.linux.x86_64.so
        platform_args=()
        ;;
    MINGW*|MSYS*)
        library=godot_dualsense.windows.x86_64.dll
        platform_args=()
        ;;
    *) printf 'Unsupported build host.\n' >&2; exit 1 ;;
esac

if [[ ! -e "$dependency" ]]; then
    mkdir -p "$root/third_party"
    git clone --branch godot-4.3-stable --depth 1 https://github.com/godotengine/godot-cpp.git "$dependency"
fi
if [[ ! -e "$dependency/.git" ]] || [[ "$(git -C "$dependency" rev-parse HEAD)" != "$godot_cpp_sha" ]]; then
    printf 'Expected godot-cpp at %s in %s\n' "$godot_cpp_sha" "$dependency" >&2
    exit 1
fi

build="$root/build"
artifacts="$build/artifacts"
addon_bin="$root/addons/godot_dualsense/bin"
cmake -S "$root" -B "$build" \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_LIBRARY_OUTPUT_DIRECTORY_RELEASE="$artifacts" \
    -DCMAKE_RUNTIME_OUTPUT_DIRECTORY_RELEASE="$artifacts" \
    -DDUALSENSE_BUILD_GDEXTENSION=ON \
    -DDUALSENSE_BUILD_TESTS=ON \
    -DDUALSENSE_ENABLE_TEST_HOOKS="$test_hooks" \
    -DGODOTCPP_DIR="$dependency" \
    ${platform_args[@]+"${platform_args[@]}"}
cmake --build "$build" --config Release --parallel "${CMAKE_BUILD_PARALLEL_LEVEL:-4}"
ctest --test-dir "$build" -C Release --output-on-failure --no-tests=error

mkdir -p "$addon_bin"
binary="$addon_bin/$library"
cp "$artifacts/$library" "$binary"
if [[ "$library" == *.dylib ]]; then
    strip -x "$binary"
    codesign --force --sign - "$binary"
    lipo -info "$binary"
    lipo -verify_arch arm64 "$binary"
    lipo -verify_arch x86_64 "$binary"
fi

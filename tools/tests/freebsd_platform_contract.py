#!/usr/bin/env python3
"""Static contract for FreeBSD build, runtime, validation, and CI coverage."""

from __future__ import annotations

from pathlib import Path


ROOT = Path(__file__).resolve().parents[2]


def read(relative_path: str) -> str:
    return (ROOT / relative_path).read_text(encoding="utf-8")


def require(haystack: str, needle: str, context: str) -> None:
    if needle not in haystack:
        raise AssertionError(f"Missing {needle!r} in {context}")


def main() -> None:
    meson = read("meson.build")
    posix_net = read("src/sys/posix/posix_net.cpp")
    posix_main = read("src/sys/posix/posix_main.cpp")
    posix_update = read("src/sys/posix/posix_update.cpp")
    linux_main = read("src/sys/linux/main.cpp")
    vk_image = read("src/renderer/Vulkan/vk_Image.cpp")
    glew_ext = read("src/external/glew/glew.h")
    glew_sub = read("subprojects/glew/include/glew.h")
    jsoncpp_patch = read("subprojects/packagefiles/jsoncpp/fast-double.patch")
    validator = read("tools/validation/openq4_validate.py")
    ded_smoke = read("tools/tests/linux_dedicated_server_smoke.py")
    stage_fast = read("tools/build/stage_fast_install.py")
    renderer_matrix = read("tools/tests/renderer_validation_matrix.py")
    workflow = read(".github/workflows/freebsd-build.yml")

    # Unified Unix desktop support, cross-DSO sanitizer vptr exclusion, and desktop metadata.
    for token in (
        "is_unix_desktop = host_system == 'linux' or host_system == 'freebsd'",
        "if host_system in ['linux', 'freebsd', 'android', 'darwin']",
        "if is_unix_desktop",
        "dependency('threads')",
    ):
        require(meson, token, "meson.build FreeBSD integration")

    # POSIX / FreeBSD platform implementation contracts.
    require(posix_net, "defined( __FreeBSD__ )", "posix_net.cpp getifaddrs() IPv4 enumeration on FreeBSD")
    require(posix_main, "vm.swap_reserved", "posix_main.cpp FreeBSD swap free calculation")
    require(posix_update, "/usr/local/lib/libcurl.so.4", "posix_update.cpp FreeBSD libcurl lookup")
    require(linux_main, "machdep.tsc_freq", "linux/main.cpp FreeBSD TSC frequency fallback")

    # LP64 and FreeBSD 14.5 libc++ / header portability guards.
    require(vk_image, "uint64_t &storageGen,", "vk_Image.cpp LP64 storageGen type")
    require(glew_ext, "defined(__FreeBSD__)", "src/external/glew/glew.h FreeBSD stdint guard")
    require(glew_sub, "defined(__FreeBSD__)", "subprojects/glew/include/glew.h FreeBSD stdint guard")
    require(jsoncpp_patch, "_LIBCPP_VERSION >= 200000", "jsoncpp fast-double.patch LLVM 20+ libc++ from_chars")
    require(jsoncpp_patch, "JSONCPP_OPENQ4_FREEBSD_FTZ_GUARD", "jsoncpp fast-double.patch FreeBSD FTZ fallback guard")

    # Tooling, validation, and FreeBSD CI workflow contracts.
    for token in (
        "def host_is_freebsd()",
        "FREEBSD_DEDICATED_COMMON_ALLOWED_NEEDED",
        "validate_freebsd_launch_metadata",
        "validate_freebsd_dedicated_runtime_dependencies",
    ):
        require(validator, token, "openq4_validate.py FreeBSD ELF and dedicated dependency checks")

    require(ded_smoke, 'sys.platform.startswith("freebsd")', "dedicated smoke FreeBSD host support")
    require(stage_fast, 'platform_name.startswith("freebsd")', "stage_fast_install.py FreeBSD support")
    require(renderer_matrix, 'sys.platform.startswith("freebsd")', "renderer_validation_matrix.py FreeBSD Vulkan support")

    for token in (
        "vmactions/freebsd-vm@v1",
        "-Dbuild_native_tests=true",
        "openQ4-updater_x64",
        "openq4.desktop",
        "tools/validation/openq4_validate.py",
        "tools/tests/freebsd_platform_contract.py",
        "tools/tests/linux_dedicated_server_smoke.py",
    ):
        require(workflow, token, ".github/workflows/freebsd-build.yml FreeBSD CI verification")

    print("freebsd_platform_contract: ok")


if __name__ == "__main__":
    main()

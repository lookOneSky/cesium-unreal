"""Configure and install cesium-native with Visual Studio 2026."""

# region das
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys


SOURCE_DIR = Path(__file__).resolve().parent
BUILD_DIR = SOURCE_DIR / "build-vs2026"


def read_build_cache():
    cache_file = BUILD_DIR / "CMakeCache.txt"
    if not cache_file.is_file():
        return {}
    # Reuse the configuration that already built this directory successfully.
    cache = {}
    for line in cache_file.read_text(encoding="utf-8", errors="replace").splitlines():
        key, separator, value = line.partition("=")
        if separator and ":" in key and not key.startswith(("#", "//")):
            cache[key.split(":", 1)[0]] = value
    return cache


def remove_build_directory():
    resolved = BUILD_DIR.resolve()
    if resolved.parent != SOURCE_DIR or resolved.name != "build-vs2026":
        raise RuntimeError(f"Refusing to remove build directory outside extern: {resolved}")
    if BUILD_DIR.is_symlink():
        raise RuntimeError(f"Refusing to remove a linked build directory: {BUILD_DIR}")
    if resolved.exists():
        shutil.rmtree(resolved)


def find_visual_studio(cache):
    configured = os.environ.get("CESIUM_VS_ROOT") or cache.get("CMAKE_GENERATOR_INSTANCE")
    if configured:
        return Path(configured)
    vswhere = Path(os.environ.get("ProgramFiles(x86)", "C:/Program Files (x86)")) / (
        "Microsoft Visual Studio/Installer/vswhere.exe"
    )
    if vswhere.is_file():
        result = subprocess.run(
            [str(vswhere), "-products", "*", "-version", "[18.0,19.0)",
             "-latest", "-property", "installationPath"],
            check=True, capture_output=True, text=True,
        )
        if result.stdout.strip():
            return Path(result.stdout.strip())
    return Path("S:/Soft/VS2026")


def run(command):
    print(subprocess.list2cmdline(command), flush=True)
    subprocess.run(command, cwd=SOURCE_DIR, check=True)


def configure(args, cache):
    ue_root = Path(args.ue_root).resolve()
    if not (ue_root / "Engine/Build/Build.version").is_file():
        raise RuntimeError(f"Invalid Unreal Engine root: {ue_root}")
    if not (ue_root / "Engine/Source/ThirdParty/OpenSSL").is_dir():
        raise RuntimeError(f"Unreal Engine OpenSSL was not found: {ue_root}")
    vs_root = find_visual_studio(cache).resolve()
    if not (vs_root / "MSBuild/Microsoft/VC/v180").is_dir():
        raise RuntimeError(f"Visual Studio 2026 was not found: {vs_root}")
    if not shutil.which("cmake"):
        raise RuntimeError("CMake was not found in PATH")
    generator = "Visual Studio 18 2026"
    expected = {
        "CMAKE_GENERATOR": generator,
        "CMAKE_GENERATOR_PLATFORM": "x64",
        "CMAKE_GENERATOR_TOOLSET": args.toolset,
        "CMAKE_GENERATOR_INSTANCE": str(vs_root),
        "CMAKE_HOME_DIRECTORY": str(SOURCE_DIR),
        "UNREAL_ENGINE_ROOT": str(ue_root),
        "EZVCPKG_BASEDIR": str(Path(args.cache).resolve()),
    }
    conflicts = []
    for key, requested in expected.items():
        if key not in cache:
            continue
        previous = cache[key]
        if key in ("CMAKE_GENERATOR_INSTANCE", "CMAKE_HOME_DIRECTORY",
                   "UNREAL_ENGINE_ROOT", "EZVCPKG_BASEDIR"):
            previous = os.path.normcase(str(Path(previous).resolve()))
            requested = os.path.normcase(str(Path(requested).resolve()))
        if previous != requested:
            conflicts.append(f"  {key}: cached={cache[key]!r}, requested={expected[key]!r}")
    if conflicts:
        raise RuntimeError(
            "Build cache conflicts with the requested configuration:\n"
            + "\n".join(conflicts)
            + "\nRun build-vs2026.bat clean before changing the build configuration."
        )
    os.environ["UNREAL_ENGINE_ROOT"] = ue_root.as_posix()
    # Keep vcpkg dependencies on the same MSVC family as cesium-native.
    for option in args.toolset.split(","):
        if option.startswith("version="):
            version = option.split("=", 1)[1]
            os.environ["VCPKG_PLATFORM_TOOLSET_VERSION"] = ".".join(version.split(".")[:2])
            break
    run([
        "cmake", "-S", str(SOURCE_DIR), "-B", str(BUILD_DIR),
        "-G", generator, "-A", "x64", "-T", args.toolset,
        f"-DCMAKE_GENERATOR_INSTANCE={vs_root}",
        f"-DUNREAL_ENGINE_ROOT={ue_root.as_posix()}",
        f"-DEZVCPKG_BASEDIR={args.cache}",
        "-DCMAKE_POLICY_VERSION_MINIMUM=3.5", "-DCMAKE_CXX_FLAGS=-MP -WX- /EHsc",
    ])


def main():
    cache = read_build_cache()
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("action", nargs="?", default="all",
                        choices=["all", "configure", "debug", "release", "clean", "help"])
    parser.add_argument("--ue-root", default=os.environ.get(
        "UE_ROOT", cache.get("UNREAL_ENGINE_ROOT", "D:/soft/UnrealEngine/UE_5.8")))
    parser.add_argument("--cache", default=os.environ.get(
        "EZVCPKG_BASEDIR", cache.get("EZVCPKG_BASEDIR", "S:/Soft/ezvcpkg")))
    parser.add_argument("--toolset", default=os.environ.get(
        "CESIUM_VS_TOOLSET", cache.get(
            "CMAKE_GENERATOR_TOOLSET", "v143,version=14.44.35207,host=x64")))
    args = parser.parse_args()
    if args.action == "help":
        parser.print_help()
        return
    if args.action == "clean":
        remove_build_directory()
        return
    configure(args, cache)
    configurations = {"all": ["Debug", "Release"], "debug": ["Debug"],
                      "release": ["Release"], "configure": []}[args.action]
    for config in configurations:
        run(["cmake", "--build", str(BUILD_DIR), "--config", config,
             "--target", "install", "--", "/m", "/v:m"])


if __name__ == "__main__":
    try:
        main()
    except (RuntimeError, OSError, subprocess.CalledProcessError) as error:
        print(f"[error] {error}", file=sys.stderr)
        sys.exit(1)
# endregion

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


def remove_build_directory():
    resolved = BUILD_DIR.resolve()
    if resolved.parent != SOURCE_DIR or resolved.name != "build-vs2026":
        raise RuntimeError(f"Refusing to remove build directory outside extern: {resolved}")
    if BUILD_DIR.is_symlink():
        raise RuntimeError(f"Refusing to remove a linked build directory: {BUILD_DIR}")
    if resolved.exists():
        shutil.rmtree(resolved)


def find_visual_studio():
    configured = os.environ.get("CESIUM_VS_ROOT")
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


def configure(args):
    ue_root = Path(args.ue_root).resolve()
    if not (ue_root / "Engine/Build/Build.version").is_file():
        raise RuntimeError(f"Invalid Unreal Engine root: {ue_root}")
    if not (ue_root / "Engine/Source/ThirdParty/OpenSSL").is_dir():
        raise RuntimeError(f"Unreal Engine OpenSSL was not found: {ue_root}")
    vs_root = find_visual_studio()
    if not (vs_root / "MSBuild/Microsoft/VC/v180").is_dir():
        raise RuntimeError(f"Visual Studio 2026 was not found: {vs_root}")
    if not shutil.which("cmake"):
        raise RuntimeError("CMake was not found in PATH")
    generator = "Visual Studio 18 2026"
    cache = BUILD_DIR / "CMakeCache.txt"
    if cache.is_file() and f"CMAKE_GENERATOR:INTERNAL={generator}" not in cache.read_text(
        encoding="utf-8", errors="replace"
    ):
        remove_build_directory()
    os.environ["UNREAL_ENGINE_ROOT"] = ue_root.as_posix()
    run([
        "cmake", "-S", str(SOURCE_DIR), "-B", str(BUILD_DIR),
        "-G", generator, "-A", "x64", "-T", args.toolset,
        f"-DCMAKE_GENERATOR_INSTANCE={vs_root}",
        f"-DUNREAL_ENGINE_ROOT={ue_root.as_posix()}",
        f"-DEZVCPKG_BASEDIR={args.cache}",
        "-DCMAKE_POLICY_VERSION_MINIMUM=3.5", "-DCMAKE_CXX_FLAGS=-MP -WX- /EHsc",
    ])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("action", nargs="?", default="all",
                        choices=["all", "configure", "debug", "release", "clean", "help"])
    parser.add_argument("--ue-root", default=os.environ.get(
        "UE_ROOT", "S:/Soft/UE532LocalBuilds_20260226/Engine/Windows"))
    parser.add_argument("--cache", default=os.environ.get("EZVCPKG_BASEDIR", "F:/.ezvcpkg"))
    parser.add_argument("--toolset", default=os.environ.get(
        "CESIUM_VS_TOOLSET", "v143,version=14.34.31933,host=x64"))
    args = parser.parse_args()
    if args.action == "help":
        parser.print_help()
        return
    if args.action == "clean":
        remove_build_directory()
        return
    configure(args)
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

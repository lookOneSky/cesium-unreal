"""Build and package Cesium native libraries with Emscripten/Clang for UE 5.9 wasm64."""

# region das
import argparse
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import zipfile


EXTERN = Path(__file__).resolve().parent
PLUGIN = EXTERN.parent
PROJECT = PLUGIN.parents[1]


def build_environment():
    env = os.environ.copy()
    if os.name == "nt":
        import winreg

        names = ("WASM_EMSDK_ROOT", "EMSDK", "UE_ROOT", "UNREAL_ENGINE_ROOT",
                 "EZVCPKG_BASEDIR", "HTTP_PROXY", "HTTPS_PROXY", "NO_PROXY")
        locations = ((winreg.HKEY_CURRENT_USER, "Environment"),
                     (winreg.HKEY_LOCAL_MACHINE, r"SYSTEM\CurrentControlSet\Control\Session Manager\Environment"))
        for hive, location in locations:
            try:
                with winreg.OpenKey(hive, location) as key:
                    for name in names:
                        if env.get(name):
                            continue
                        try:
                            value, _ = winreg.QueryValueEx(key, name)
                        except FileNotFoundError:
                            continue
                        if value:
                            env[name] = winreg.ExpandEnvironmentStrings(str(value))
            except FileNotFoundError:
                continue
    return env


def package_outputs(output):
    headers = PLUGIN / "Source/ThirdParty/Wasm/include"
    libraries = PLUGIN / "Source/ThirdParty/lib/Emscripten-wasm64-Release"
    report_path = PROJECT / "Saved/BuildLogs/CesiumWasm/Result.json"
    report = json.loads(report_path.read_text(encoding="utf-8"))
    if not report.get("success") or Path(report.get("plugin", "")).resolve() != PLUGIN:
        raise RuntimeError("No successful Cesium Wasm build report for this plugin.")
    archives = sorted(libraries.glob("*.a"))
    if not (headers / "CesiumAsync/IAssetResponse.h").is_file() or not archives:
        raise RuntimeError("The Wasm headers or static libraries are missing.")
    if report.get("library_count") != len(archives):
        raise RuntimeError("The installed libraries do not match the build report.")
    if output.is_relative_to(headers) or output.is_relative_to(libraries):
        raise RuntimeError("The ZIP output must be outside the installed headers and libraries.")
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.NamedTemporaryFile(dir=output.parent, prefix=output.stem + "-", suffix=".tmp", delete=False) as temporary:
        temporary_path = Path(temporary.name)
    try:
        with zipfile.ZipFile(temporary_path, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=6) as bundle:
            for path in sorted(headers.rglob("*")):
                if path.is_file():
                    bundle.write(path, path.relative_to(PLUGIN).as_posix())
            for path in archives:
                bundle.write(path, path.relative_to(PLUGIN).as_posix())
            bundle.writestr("BuildInfo.json", json.dumps(report, ensure_ascii=False, indent=2) + "\n")
        temporary_path.replace(output)
    finally:
        temporary_path.unlink(missing_ok=True)
    print("[package]", output, flush=True)


def main():
    env = build_environment()
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--engine-root", type=Path, default=Path(env.get("UE_ROOT") or env.get("UNREAL_ENGINE_ROOT") or "C:/Program Files/Epic Games/UE_5.9"))
    parser.add_argument("--emsdk-root", type=Path, help="Emscripten 6.0.10 SDK; defaults to persistent WASM_EMSDK_ROOT or EMSDK")
    parser.add_argument("--vcpkg-base", type=Path)
    parser.add_argument("--pkg-config", type=Path)
    parser.add_argument("--msys-root", type=Path)
    parser.add_argument("--jobs", type=int, choices=range(1, 33), default=4)
    parser.add_argument("--output", type=Path, default=EXTERN / "build-wasm64/CesiumNative-wasm64-Release.zip", help="Destination ZIP (paths inside are relative to the plugin)")
    parser.add_argument("--dry-run", action="store_true", help="Check tools and print commands without building or creating a ZIP")
    args = parser.parse_args()
    output = args.output.resolve()
    if output.suffix.lower() != ".zip":
        parser.error("--output must name a .zip file")
    builder = PROJECT / "Script/BuildCesiumWasm.py"
    if not builder.is_file():
        raise RuntimeError("The project build script is missing: " + str(builder))
    command = [sys.executable, "-u", str(builder), "--engine-root", str(args.engine_root.resolve()), "--jobs", str(args.jobs)]
    for option in ("emsdk_root", "vcpkg_base", "pkg_config", "msys_root"):
        value = getattr(args, option)
        if value is not None:
            command.extend(["--" + option.replace("_", "-"), str(value.resolve())])
    if args.dry_run:
        command.append("--dry-run")
    print("[build]", subprocess.list2cmdline(command), flush=True)
    subprocess.run(command, cwd=PROJECT, env=env, check=True)
    if args.dry_run:
        print("[package plan] Source/ThirdParty/Wasm/include + Source/ThirdParty/lib/Emscripten-wasm64-Release ->", output, flush=True)
        return 0
    package_outputs(output)
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except subprocess.CalledProcessError as error:
        print("[failed] Build command exited with code", error.returncode, file=sys.stderr)
        raise SystemExit(error.returncode)
    except (OSError, RuntimeError, ValueError) as error:
        print("[failed]", error, file=sys.stderr)
        raise SystemExit(1)
# endregion

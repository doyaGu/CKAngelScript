"""Build immutable CKAS tags with one modular SDL engine in the release job."""
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import zipfile


def run(*args):
    subprocess.run(args, check=True)


target = sys.argv[1]
platform, arch = target.split("-")
prefix = Path("dyncall-sdk").resolve()
archive = Path("dyncall.zip")
run("curl", "-fLsS", "--retry", "3", "-o", archive, "https://dyncall.org/r1.4/dyncall-1.4.zip")
if hashlib.sha256(archive.read_bytes()).hexdigest() != "877d62fe1beb41e21c9518144065074b35331aeeee303d6452e2482a5cb6500e":
    raise RuntimeError("unexpected DynCall archive")
with zipfile.ZipFile(archive) as z:
    z.extractall("dep")

opts = ["-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_POLICY_VERSION_MINIMUM=3.5",
        "-DCMAKE_POSITION_INDEPENDENT_CODE=ON"]
run("cmake", "-S", "dep/dyncall-1.4", "-B", "dc", *opts, f"-DCMAKE_INSTALL_PREFIX={prefix}")
run("cmake", "--build", "dc", "--target", "install", "-j", "3")
Path("engine/CMakeLists.txt").write_text("""cmake_minimum_required(VERSION 3.25)
project(ReleaseTests LANGUAGES C CXX)
enable_testing()
find_package(SDL3 CONFIG REQUIRED)
add_subdirectory(VxMath)
add_subdirectory(CK2)
add_subdirectory("${PLUGIN}" plugin)
""")
for version in ["0.7.0", "0.7.1"]:
    plugin = Path("v" + version).resolve()
    build = Path("build-" + version)
    run("cmake", "-S", "engine", "-B", build, *opts, f"-DPLUGIN={plugin.as_posix()}",
        "-DCKAS_ENABLE_DYNCALL=ON", "-DCKAS_BUILD_SELF_TESTS=ON", "-DCKAS_RUNTIME=sdl",
        f"-DCKAS_ANGELSCRIPT_ROOT={plugin.as_posix()}/deps/angelscript",
        f"-DCMAKE_PREFIX_PATH={prefix.as_posix()};{os.environ['SDL_ROOT']}")
    run("cmake", "--build", build, "--target", "CKAngelScriptCoreTests", "CKAngelScriptEngineTests", "-j", "3")
    out = Path("packages")
    out.mkdir(exist_ok=True)
    stage = Path("install-" + version)
    run("cmake", "--install", build / "plugin", "--prefix", stage)
    meta = json.loads((stage / "share/CKAngelScript/CKAngelScript.runtime.json").read_bytes())
    expected = dict(runtime="sdl", version=version, platform=platform, architecture=arch,
                    host_linkage="dynamic", angelscript_version="2.39.0")
    if any(meta.get(k) != v for k, v in expected.items()):
        raise RuntimeError(meta)
    filename = f"CKAngelScript-{version}-sdl-{target}.zip"
    shutil.make_archive(str(out / filename[:-4]), "zip", stage)
    with zipfile.ZipFile(out / filename) as z:
        z.extractall("verify-" + version)
    installed, = Path("verify-" + version, "BuildingBlocks").glob("*AngelScript.*")
    # Run the project's engine tests against the extracted binary.
    tests = (build / "plugin/tests/CTestTestfile.cmake")
    text = tests.read_text()
    binary, = (build / "plugin/src").glob("*AngelScript." + installed.suffix[1:])
    if binary.resolve().as_posix() not in text:
        raise RuntimeError("test binary path not found")
    tests.write_text(text.replace(binary.resolve().as_posix(), installed.resolve().as_posix()))
    run("ctest", "--test-dir", build, "-R", "^CKAngelScript[.]", "--no-tests=error", "--output-on-failure")
    print(filename, hashlib.sha256((out / filename).read_bytes()).hexdigest())

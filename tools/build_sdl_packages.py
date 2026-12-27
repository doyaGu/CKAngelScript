"""Build the selected CKAS revision with one modular SDL engine in the release job."""
import hashlib
import json
import os
import re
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
if target == "windows-arm64":
    # Ninja leaves CMAKE_GENERATOR_PLATFORM empty. Feed the two upstream
    # MSVC assembly objects directly to the respective static libraries.
    for lib, stem in [("dyncall", "dyncall_call"), ("dyncallback", "dyncall_callback")]:
        folder = Path("dep/dyncall-1.4") / lib
        obj = folder / "windows.obj"
        run("armasm64", "-o", obj, folder / (stem + "_arm64_masm.asm"))
        project = folder / "CMakeLists.txt"
        project.write_text(project.read_text().replace("if(MSVC)", 'if(TRUE)\n  set(ASM_SRC windows.obj)\nelseif(MSVC)', 1))
    # The upstream 2.39.0 CMake project only wires up GNU and Apple ARM64
    # assemblers. Select the shipped Windows implementation for MSVC.
    run("curl", "-fLsS", "--retry", "3", "-o", "as.zip",
        "https://www.angelcode.com/angelscript/sdk/files/angelscript_2.39.0.zip")
    if hashlib.sha256(Path("as.zip").read_bytes()).hexdigest() != "f029bea4e52c360c750d3a805b80f9317d177241fadbc8f93845e38355d11287":
        raise RuntimeError("unexpected AngelScript archive")
    with zipfile.ZipFile("as.zip") as z:
        z.extractall()
    src = Path("sdk/angelscript/source")
    # MSVC puts the this-adjustment after a pointer, including on ARM64.
    # AngelScript 2.39.0 selects the 32-bit offsets unless _M_X64 is set.
    config = src / "as_config.h"
    condition = "#ifdef _M_X64\n\t\t#define MULTI_BASE_OFFSET"
    text = config.read_text()
    if text.count(condition) != 1:
        raise RuntimeError("unexpected MSVC member pointer layout definition")
    config.write_text(text.replace(condition, "#if defined(_M_X64) || defined(_M_ARM64)\n\t\t#define MULTI_BASE_OFFSET"))
    # Windows ARM64 uses x8 for large plain aggregates, but C++ indirect
    # results take an argument slot (x0, or x1 after this). Insert it before
    # explicit arguments, including the object in CDECL_OBJFIRST wrappers.
    native = src / "as_callfunc_arm64.cpp"
    text = native.read_text()
    first = "if( callConv == ICC_CDECL_OBJFIRST || callConv == ICC_CDECL_OBJFIRST_RETURNINMEM )"
    if text.count(first) != 1:
        raise RuntimeError("unexpected Windows ARM64 argument setup")
    native.write_text(text.replace(first, """if( sysFunc->hostReturnInMemory &&
        (numGPRegArgs != 0 || (retTypeInfo->flags & COMPLEX_RETURN_MASK)) )
        gpRegArgs[numGPRegArgs++] = (asQWORD)retPointer;

    """ + first))
    # The 2.39.0 float and double wrappers must pop their saved frame
    # after the nested call. GetHFAReturnDouble receives the size in x2.
    asm = src / "as_callfunc_arm64_msvc.asm"
    text = asm.read_text()
    pop = "ldp     fp, lr, [sp,#-0x10]!"
    size = "sub     x9, x9, x1, lsr 1"
    if text.count(pop) != 2 or text.count(size) != 1:
        raise RuntimeError("unexpected Windows ARM64 assembly")
    asm.write_text(text.replace(pop, "ldp     fp, lr, [sp],#0x10")
                   .replace(size, "sub     x9, x9, x2, lsr 1"))
    run("armasm64", "-o", src / "windows.obj", asm)
    project = src.parent / "projects/cmake/CMakeLists.txt"
    project.write_text(project.read_text().replace("if(MSVC AND CMAKE_CL_64)", """
set(ARCHFLAGS windows)
list(APPEND ANGELSCRIPT_SOURCE ../../source/as_callfunc_arm64.cpp ../../source/windows.obj)
if(FALSE)"""))
run("cmake", "-S", "dep/dyncall-1.4", "-B", "dc", *opts, f"-DCMAKE_INSTALL_PREFIX={prefix}")
run("cmake", "--build", "dc", "--config", "Release", "--target", "install", "-j", "3")
Path("engine/CMakeLists.txt").write_text("""cmake_minimum_required(VERSION 3.25)
project(ReleaseTests LANGUAGES C CXX)
enable_testing()
find_package(SDL3 CONFIG REQUIRED)
add_subdirectory(VxMath)
add_subdirectory(CK2)
add_subdirectory("${PLUGIN}" plugin)
""")
def build_package():
    plugin = Path("plugin").resolve()
    version = re.search(r"project\(CKAngelScript VERSION ([0-9.]+)\)", (plugin / "CMakeLists.txt").read_text())[1]
    sdk = Path("sdk").resolve() if target == "windows-arm64" else plugin / "deps/angelscript"
    build = Path("build-" + version)
    run("cmake", "-S", "engine", "-B", build, *opts, f"-DPLUGIN={plugin.as_posix()}",
        "-DCKAS_ENABLE_DYNCALL=ON", "-DCKAS_BUILD_SELF_TESTS=ON", "-DCKAS_RUNTIME=sdl",
        f"-DCKAS_ANGELSCRIPT_ROOT={sdk.as_posix()}",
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
    log = build.resolve() / "ckas-engine.log"
    os.environ["CKAS_LOG_PATH"] = str(log)
    try:
        run("ctest", "--test-dir", build, "-R", "^CKAngelScript[.]", "--no-tests=error", "--output-on-failure")
    except subprocess.CalledProcessError:
        for report in (log, *build.rglob("CKAS-*.log")):
            if report.exists():
                print(report.read_text(errors="replace")[-6000:])
        raise
    print(filename, hashlib.sha256((out / filename).read_bytes()).hexdigest())



build_package()

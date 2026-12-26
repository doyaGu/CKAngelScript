"""Build a Windows Release ZIP, then run ABI and engine tests against its contents."""
import argparse
import json
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import zipfile

ROOT = Path(__file__).resolve().parents[1]
API8 = "bddeaba25650b5ea18ab211177f07f9108b781a9"  # v0.6.0


def baseline(path):
    return subprocess.check_output(["git", "show", f"{API8}:{path}"], cwd=ROOT).decode("utf-8")


def exports(header):
    return set(re.findall(r"(?m)^CKAS_API\s+[^;(]*?\b(CK\w+)\s*\(", header))


def consumers(work, sdk):
    old = baseline("include/CKAngelScript.h")
    host = baseline("tests/ScriptEngineIntegrationTest.cpp")
    # Only update the host version negotiation. Do not rebuild it with the new ABI.
    guard = "GetApiVersion() != CKAS_API_VERSION"
    if host.count(guard) != 1:
        raise ValueError("Unexpected API 8 host version guard")
    host = host.replace(guard, "GetApiVersion() < CKAS_API_VERSION || GetApiVersion() > 9")
    (work / "CKAngelScript.h").write_text(old, encoding="utf-8")
    (work / "ScriptEngineIntegrationTest.cpp").write_text(host, encoding="utf-8")

    current = (sdk / "include/CKAngelScript.h").read_text(encoding="utf-8")
    previous, names = exports(old), exports(current)
    if len(previous) != 93 or not previous <= names or len(names) < 104:
        raise ValueError(f"Invalid API surface, missing {sorted(previous - names)}")
    # Each imported function must link against the packaged import library
    # and be resolvable by the OS when the consumer starts.
    source = ['#include <CKAngelScript.h>', 'int main() {']
    for name in sorted(names):
        source.append(f"    auto volatile p_{name} = &{name}; if (!p_{name}) return 1;")
    source.append("    return CKAngelScriptGetApiVersion() == 9 ? 0 : 2;\n}")
    (work / "Exports.cpp").write_text("\n".join(source), encoding="utf-8")
    print(f"Checking {len(names)} packaged imports including {len(previous)} from API 8", flush=True)


def run(*args):
    subprocess.run(args, check=True, cwd=ROOT)


def verify(build, output):
    cache = dict(re.findall(r"^(\w+):\w+=(.*)$", (build / "CMakeCache.txt").read_text(encoding="utf-8"), re.M))
    runtime = cache["CKAS_RUNTIME"]
    arch = {"virtools": "x86", "sdl": "x64"}[runtime]
    version = cache["CMAKE_PROJECT_VERSION"]
    if cache["CKAS_ENABLE_DYNCALL"] != "ON":
        raise ValueError("The full release profile requires DynCall")
    name = f"CKAngelScript-{version}-{runtime}-windows-{arch}.zip"
    output.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=build, prefix="verify-") as temp:
        work = Path(temp)
        stage, sdk = work / "install", work / "sdk"
        run("cmake", "--install", build, "--config", "Release", "--prefix", stage)
        archive = work / name
        with zipfile.ZipFile(archive, "w", zipfile.ZIP_DEFLATED) as package:
            for entry in sorted(stage.rglob("*")):
                if entry.is_file():
                    package.write(entry, entry.relative_to(stage))
        with zipfile.ZipFile(archive) as package:
            package.extractall(sdk)
        metadata = json.loads((sdk / "share/CKAngelScript/CKAngelScript.runtime.json").read_text())
        expected = dict(schema=1, runtime=runtime, architecture=arch, version=version,
                        platform="windows", host_linkage="dynamic", angelscript_version="2.39.0")
        for field, value in expected.items():
            if metadata.get(field) != value:
                raise ValueError(f"Bad {field} in {name}: {metadata.get(field)}")
        for file in ("include/CKAngelScript.h", "include/angelscript.h",
                     "lib/AngelScript.lib", "BuildingBlocks/AngelScript.dll"):
            if not (sdk / file).stat().st_size:
                raise ValueError(f"Empty SDK file: {file}")
        consumers(work, sdk)
        args = ["-G", cache["CMAKE_GENERATOR"]]
        if cache.get("CMAKE_GENERATOR_PLATFORM"):
            args.extend(["-A", cache["CMAKE_GENERATOR_PLATFORM"]])
        for key in ("CKAS_RUNTIME", "CKAS_ENGINE_TEST_RUNTIME_DIR", "VIRTOOLS_SDK_PATH",
                    "CMAKE_PREFIX_PATH", "CK2_DIR", "VxMath_DIR", "SDL3_DIR"):
            if cache.get(key):
                args.append(f"-D{key}={cache[key]}")
        consumer = work / "consumer"
        run("cmake", "-S", ROOT / "tests/package", "-B", consumer, *args,
            f"-DSDK={sdk.as_posix()}", f"-DBASELINE={work.as_posix()}", "-DCMAKE_BUILD_TYPE=Release")
        run("cmake", "--build", consumer, "--config", "Release", "-j", "3")
        run("ctest", "--test-dir", consumer, "-C", "Release", "--no-tests=error", "--output-on-failure")
        shutil.copyfile(archive, output / name)
        print(f"Verified {output / name}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    verify(args.build.resolve(), args.output.resolve())

#!/usr/bin/env python3
"""Build host tests and independent PS2DEV fixtures with CMake, then run tests."""

import argparse
import concurrent.futures
import hashlib
import json
import multiprocessing
import os
import re
import resource
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import time
from types import SimpleNamespace
import unittest

FIXTURES = None


def available_test_cpus():
    """Use the CPUs available to this process, including affinity and quota."""
    process_count = getattr(os, "process_cpu_count", os.cpu_count)() or 1
    if hasattr(os, "sched_getaffinity"):
        process_count = min(process_count, len(os.sched_getaffinity(0)))
    try:
        quota, period = Path("/sys/fs/cgroup/cpu.max").read_text().split()
        if quota != "max":
            process_count = min(process_count, max(1, (int(quota) + int(period) - 1) // int(period)))
    except (OSError, ValueError):
        pass
    return max(1, process_count)


def fixture_compiler_command(command):
    """Bound ordinary fixture codegen; preserve explicit thread-count tests."""
    # Standalone VU kernel emission is already serial and rejects --threads.
    if "--vu-only" in command:
        return command
    if "--threads" not in command and "--emit" in command:
        index = command.index("--emit") + 1
        if index < len(command) and command[index] in ("obj", "objects", "thinlto-llvm"):
            return [*command, "--threads", "1"]
    return command


def run_preparation_tasks(tasks, workers):
    print(f"Preparing {len(tasks)} independent homebrew pipelines; up to {workers} workers", flush=True)
    def run(task):
        started = time.monotonic()
        result = task()
        print(f"{task.__name__}: prepared ({time.monotonic() - started:.1f}s)", flush=True)
        return result
    if workers == 1:
        return [run(task) for task in tasks]
    with concurrent.futures.ThreadPoolExecutor(max_workers=min(workers, len(tasks))) as pool:
        # Drain every submitted pipeline before propagating a failure. Inputs
        # and output directories are distinct; LLVM objects never cross tasks.
        futures = [pool.submit(run, task) for task in tasks]
        concurrent.futures.wait(futures)
        return [future.result() for future in futures]


def check_gs_group_coverage():
    """Check every original case once per engine, plus full raw engine parity."""
    root = FIXTURES.build / "homebrew/homebrew-gs/groups"
    coverage = {"auto": [], "interpreter": []}
    compared = []
    total = None
    for group in range(9):
        directory = root / str(group)
        executions = {}
        for engine in coverage:
            execution = json.loads((directory / f"gs-{engine}" / "execution.json").read_text())
            if total is None:
                total = execution["total_cases"]
            if execution["total_cases"] != total or execution["group"] != group:
                raise RuntimeError(f"GS group {group}: inconsistent coverage metadata")
            coverage[engine].extend(execution["primary_cases"])
            executions[engine] = execution
        if executions["auto"]["primary_cases"] != executions["interpreter"]["primary_cases"]:
            raise RuntimeError(f"GS group {group}: different engine case selections")
        auto = directory / "gs-auto"
        interpreter = directory / "gs-interpreter"
        # All snapshots and FIFO/display data include the exact same initial
        # state in these two runs. Unused VRAM need not match another group.
        auto_files = sorted(p.name for p in auto.iterdir() if p.suffix in (".bin", ".rgba"))
        interpreter_files = sorted(p.name for p in interpreter.iterdir() if p.suffix in (".bin", ".rgba"))
        if auto_files != interpreter_files:
            raise RuntimeError(f"GS group {group}: different raw artifact sets")
        for name in auto_files:
            left = hashlib.sha256((auto / name).read_bytes()).hexdigest()
            right = hashlib.sha256((interpreter / name).read_bytes()).hexdigest()
            if left != right:
                raise RuntimeError(f"GS group {group}: engine mismatch in {name}")
            compared.append({"group": group, "file": name, "sha256": left})
    for engine, indices in coverage.items():
        if sorted(indices) != list(range(total)):
            raise RuntimeError(f"GS {engine}: omitted or duplicated primary cases")
    report = {"cases_per_engine": total, "groups": 9, "coverage": coverage,
              "equal_raw_artifacts": compared}
    (root / "coverage.json").write_text(json.dumps(report, indent=2) + "\n")
    print(f"GS coverage: {total} cases once per engine; {len(compared)} raw artifacts identical", flush=True)


def execute_test_group(fixtures, identifiers, log_path):
    """A spawned process owns globals, CWD and every Vulkan/SDL main thread."""
    global FIXTURES
    FIXTURES = fixtures
    os.chdir(fixtures.build)
    _, hard = resource.getrlimit(resource.RLIMIT_CORE)
    resource.setrlimit(resource.RLIMIT_CORE, (0, hard))
    # Capture subprocess diagnostics as well as unittest output without sharing
    # stdout between workers. Each group gets a distinct retained log.
    with open(log_path, "w", buffering=1) as log:
        os.dup2(log.fileno(), 1)
        os.dup2(log.fileno(), 2)
        suite = unittest.TestSuite(globals()[cls](method) for cls, method in identifiers)
        started = time.monotonic()
        result = unittest.TextTestRunner(stream=log, verbosity=2).run(suite)
        return {"success": result.wasSuccessful(), "tests": result.testsRun,
                "failures": len(result.failures), "errors": len(result.errors),
                "skipped": len(result.skipped), "seconds": time.monotonic() - started}


def run_parallel_tests(suite, workers):
    # These suites publish/reuse common VU/EE outputs. Keep their original
    # order within one worker; other domains own disjoint fixture directories.
    compiler_classes = {"VuExecutionTests", "SerialRuntimeTests", "LlvmLoweringTests",
                        "NativeInfrastructureTests", "VuPrecompileTests",
                        "VuFullExecutionTests", "EeOverlayTests", "EeMmiExecutionTests"}
    groups = {}
    for class_suite in suite:
        for test in class_suite:
            cls, method = type(test).__name__, test._testMethodName
            group = cls
            if cls in compiler_classes:
                group = "shared-ee-vu-artifacts"
            elif cls == "Ps2IrTests" or (cls == "SdlPreparationTests" and method == "test_sdl_native_startup_and_absent_peer"):
                group = "graphical-frontend-and-sdl"
            elif cls == "SdlPreparationTests":
                group = method if method.startswith("test_gs_") else "iop-artifacts"
            elif cls in ("GsModuleTests", "GsHomebrewTests"):
                group = method
            groups.setdefault(group, []).append((cls, method))
    directory = FIXTURES.build / "test-results"
    directory.mkdir(exist_ok=True)
    print(f"Running {sum(map(len, groups.values()))} tests in {len(groups)} independent groups; "
          f"up to {workers} worker processes", flush=True)
    started = time.monotonic()
    results = {}
    # Ordinary fixture compilation is explicitly serial. Only tests of the
    # compiler pool reserve extra slots: two workers for the focused C++ cases,
    # or the full budget for CLI tests which deliberately request --threads 0.
    def weight_for(name):
        if any(cls == "LlvmLoweringTests" for cls, _ in groups[name]):
            return workers
        return min(workers, 2) if name == "AotParallelTests" else 1
    with concurrent.futures.ProcessPoolExecutor(max_workers=min(workers, len(groups) or 1),
                                               mp_context=multiprocessing.get_context("spawn")) as pool:
        queued = list(groups)
        pending = {}
        free_workers = workers
        while queued or pending:
            for name in queued[:]:
                weight = weight_for(name)
                if weight > free_workers:
                    continue
                future = pool.submit(execute_test_group, FIXTURES, groups[name], directory / f"{name}.log")
                pending[future] = (name, weight)
                free_workers -= weight
                queued.remove(name)
            done, _ = concurrent.futures.wait(pending, timeout=60,
                                              return_when=concurrent.futures.FIRST_COMPLETED)
            if not done:
                print(f"Still running after {time.monotonic() - started:.0f}s: "
                      + ", ".join(name for name, _ in pending.values()), flush=True)
            for future in done:
                name, weight = pending.pop(future)
                free_workers += weight
                try:
                    result = future.result()
                except Exception as error:
                    result = {"success": False, "tests": 0, "errors": 1, "message": str(error)}
                results[name] = result
                print(f"{name}: {'PASS' if result['success'] else 'FAIL'} "
                      f"({result.get('seconds', 0):.1f}s)", flush=True)
                if not result["success"]:
                    log = directory / f"{name}.log"
                    print(log.read_text() if log.exists() else result.get("message", "worker failed"), file=sys.stderr)
    report = {"workers": workers, "seconds": time.monotonic() - started,
              "groups": {name: results[name] for name in groups}}
    (directory / "parallel.json").write_text(json.dumps(report, indent=2) + "\n")
    return 0 if all(result["success"] for result in results.values()) else 1

def crc32c(data):
    value = 0xffffffff
    for byte in data:
        value ^= byte
        for _ in range(8):
            value = (value >> 1) ^ (0x82f63b78 if value & 1 else 0)
    return value ^ 0xffffffff

def build_environment(build, jobs):
    root = Path(__file__).resolve().parents[1]
    cmake = shutil.which("cmake")
    if not cmake:
        raise RuntimeError("CMake must be available on PATH")
    for name in ("PS2DEV", "PS2SDK"):
        value = os.environ.get(name)
        if not value or not Path(value).is_dir():
            raise RuntimeError(f"{name} must point to an installed PS2 development directory")
    toolchain = Path(os.environ["PS2DEV"]) / "share/ps2dev.cmake"
    if not toolchain.is_file():
        raise RuntimeError(f"Missing PS2DEV CMake toolchain: {toolchain}")
    for tool in ("mips64r5900el-ps2-elf-gcc", "mips64r5900el-ps2-elf-g++",
                 "mips64r5900el-ps2-elf-as", "mips64r5900el-ps2-elf-ld",
                 "mips64r5900el-ps2-elf-pkg-config", "mips64r5900el-ps2-elf-readelf",
                 "mips64r5900el-ps2-elf-objcopy", "dvp-as", "dvp-objcopy"):
        if shutil.which(tool) is None:
            raise RuntimeError(f"Missing PS2 development tool on PATH: {tool}")
    return SimpleNamespace(root=root, build=build.resolve(), cmake=cmake,
                           toolchain=toolchain.resolve(), jobs=jobs)


def build_fixture(environment, name, extra_options=()):
    root, build, cmake, toolchain = environment.root, environment.build, environment.cmake, environment.toolchain
    directory = build / "homebrew" / name
    subprocess.run([
        cmake, "-S", str(root / "tests/homebrew" / name), "-B", str(directory),
        f"-DCMAKE_TOOLCHAIN_FILE={toolchain}", "-DCMAKE_BUILD_TYPE=Release", *extra_options,
    ], check=True, timeout=120)
    subprocess.run([cmake, "--build", str(directory), "--config", "Release", "--parallel", str(environment.jobs)],
                   check=True, timeout=120)
    return directory


def build_serial(environment):
    directory = environment.build / "homebrew/hello-reemotion-serial"
    build_fixture(environment, "hello-reemotion-serial", (
        f"-DCMAKE_RUNTIME_OUTPUT_DIRECTORY={directory}",
        f"-DCMAKE_RUNTIME_OUTPUT_DIRECTORY_RELEASE={directory}",
    ))
    return (directory / "hello-reemotion-serial.elf").resolve(strict=True)


def build_iop_fixture(environment):
    directory = environment.build / "homebrew/iop-minimal"
    subprocess.run([environment.cmake, "-S", str(environment.root / "tests/homebrew/iop-minimal"),
                    "-B", str(directory)], check=True, timeout=60)
    subprocess.run([environment.cmake, "--build", str(directory), "--parallel", str(environment.jobs)],
                   check=True, timeout=60)
    return (directory / "minimal.irx").resolve(strict=True)


def build_iop_suite(environment):
    directory = environment.build / "homebrew/homebrew-iop"
    subprocess.run([environment.cmake, "-S", str(environment.root / "tests/homebrew/homebrew-iop"),
                    "-B", str(directory),
                    f"-DCMAKE_TOOLCHAIN_FILE={os.environ['PS2DEV']}/share/ps2dev.cmake",
                    "-DCMAKE_BUILD_TYPE=Release"], check=True, timeout=60)
    subprocess.run([environment.cmake, "--build", str(directory), "--parallel", str(environment.jobs)],
                   check=True, timeout=60)
    return (directory / "server.irx").resolve(strict=True)


def build_decode_stubs(environment):
    directory = build_fixture(environment, "ee-decode-stubs")
    manifest = directory / "stubs-objects-Release.txt"
    paths = manifest.read_text().splitlines()
    if len(paths) != 1:
        raise RuntimeError("Expected exactly one EE decoder stub object in the CMake manifest")
    obj = Path(paths[0]).resolve(strict=True)
    # The fixture deliberately has no relocations anywhere. Do not decode symbolic placeholders.
    result = subprocess.run(["mips64r5900el-ps2-elf-readelf", "--relocs", "--wide", str(obj)],
                            env=dict(os.environ, LC_ALL="C"), capture_output=True, text=True,
                            check=True, timeout=20)
    if result.stdout.strip() != "There are no relocations in this file.":
        raise RuntimeError(f"EE decoder stub object must contain no relocations:\n{result.stdout}")
    binary = directory / "stubs.bin"
    subprocess.run(["mips64r5900el-ps2-elf-objcopy", "-O", "binary", "--only-section=.text.decoder",
                    str(obj), str(binary)], check=True, timeout=20)
    if not binary.is_file() or binary.stat().st_size == 0 or binary.stat().st_size % 4:
        raise RuntimeError("Extracted EE stub section must contain complete instruction words")
    return binary.resolve(strict=True), obj


VU_GROUPS = ("arithmetic", "smoke", "control", "memory", "upper", "q",
             "flags", "random", "transfers", "ccr", "macro")


def build_vu_homebrew(environment):
    directory = build_fixture(environment, "homebrew-vu0")
    for group in VU_GROUPS:
        stem = "vector_add" if group == "smoke" else group
        result = subprocess.run(["mips64r5900el-ps2-elf-readelf", "--relocs", "--wide",
                                 str(directory / f"{stem}.o")], capture_output=True, text=True,
                                env=dict(os.environ, LC_ALL="C"), check=True, timeout=20)
        if result.stdout.strip() != "There are no relocations in this file.":
            raise RuntimeError(f"VU group {group} has relocations:\n{result.stdout}")
        micro = directory / f"{stem}.bin"
        if not micro.is_file() or not 0 < micro.stat().st_size <= 4096 or micro.stat().st_size % 8:
            raise RuntimeError(f"VU group {group} must fit paired instructions in 4 KiB")
    return (directory / "homebrew-vu0.elf").resolve(strict=True)


class VuExecutionTests(unittest.TestCase):
    def test_shared_decoder_and_interpreter(self):
        subprocess.run([str(FIXTURES.vu_tests), "--no-colors"], env=FIXTURES.env, check=True, timeout=60)

    def test_offline_native_kernel(self):
        if FIXTURES.frontend_only:
            return  # The frontend inspection suite does not prepare native objects.
        subprocess.run([str(FIXTURES.vu_native_tests), "--no-colors"], env=FIXTURES.env, check=True, timeout=60)

    def test_arithmetic_llvm_and_objects(self):
        if FIXTURES.frontend_only:
            return
        for directory in (FIXTURES.vu0_elf.parent,):
            self.check_llvm_and_objects(directory)

    def check_llvm_and_objects(self, directory):
        level = "O3"
        output = directory / f"vu0.{level}.ll"
        subprocess.run(fixture_compiler_command([str(FIXTURES.lower_tool), str(directory / "vu0.ps2ir"), "--vu-only",
                        "--opt", level, "--output", str(output)]), check=True, timeout=120)
        subprocess.run([str(FIXTURES.llvm_opt), "-passes=verify", "-disable-output", str(output)], check=True, timeout=30)
        obj = directory / f"vu0.{level}.o"
        symbols = subprocess.run([str(FIXTURES.llvm_readelf), "--symbols", "--wide", str(obj)],
                                 capture_output=True, text=True, check=True, timeout=30).stdout
        self.assertIn("reemotion_vu0_m1_b0_v7", symbols)
        self.assertNotRegex(symbols, r"UND\s+(memcpy|memmove|memset|reemotion_mmio_\w+)\b")
        asm = subprocess.run([str(FIXTURES.llvm_objdump), "--disassemble", str(directory / "vu0.O3.o")],
                             capture_output=True, text=True, check=True, timeout=30).stdout
        (directory / "vu0.O3.asm").write_text(asm)


class Ps2ElfTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.root, cls.build = FIXTURES.root, FIXTURES.build
        cls.tests, cls.cli = FIXTURES.elf_tests, FIXTURES.elf_info
        cls.elf, cls.env = FIXTURES.elf, FIXTURES.env

    def run_cli(self, *args):
        return subprocess.run([str(self.cli), *map(str, args)], env=self.env,
                              capture_output=True, text=True, timeout=20)

    def test_doctest(self):
        subprocess.run([str(self.tests), "--no-colors"], env=self.env, check=True, timeout=60)

    def test_cli_json(self):
        result = self.run_cli(self.elf)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stderr, "")
        parsed = json.loads(result.stdout)
        self.assertEqual(parsed["header"]["class"], 32)
        self.assertEqual(parsed["header"]["machine"], 8)
        self.assertTrue(parsed["code_classification_available"])
        self.assertTrue(parsed["code_candidates"])

    def test_cli_path_with_spaces(self):
        with tempfile.TemporaryDirectory(prefix="ELF fixture ") as directory:
            destination = Path(directory) / "serial hello.elf"
            shutil.copyfile(self.elf, destination)
            result = self.run_cli(destination)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(json.loads(result.stdout), json.loads(self.run_cli(self.elf).stdout))

    def test_cli_escapes_elf_name_bytes(self):
        parsed = json.loads(self.run_cli(self.elf).stdout)
        table = parsed["section_headers"][parsed["header"]["section_name_index"]]
        text = next(s for s in parsed["section_headers"] if s["name"] == ".text")
        data = bytearray(self.elf.read_bytes())
        offset = table["offset"] + text["name_offset"]
        data[offset:offset + 3] = b'\xff"\\'
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "name-bytes.elf"
            path.write_bytes(data)
            result = self.run_cli(path)
            self.assertEqual(result.returncode, 0, result.stderr)
            names = [s["name"] for s in json.loads(result.stdout)["section_headers"]]
            self.assertIn('\xff"\\xt', names)

    def test_cli_errors(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "bad.elf"
            path.write_bytes(b"not an ELF file")
            result = self.run_cli(path)
            self.assertEqual(result.returncode, 1)
            self.assertEqual(result.stdout, "")
            self.assertIn("file offset", result.stderr)
            result = self.run_cli(Path(directory) / "missing.elf")
            self.assertEqual(result.returncode, 1)
            self.assertIn("io", result.stderr)
            # Reject oversized input before allocating or reading its payload.
            with path.open("wb") as stream:
                stream.truncate(256 * 1024 * 1024 + 1)
            result = self.run_cli(path)
            self.assertEqual(result.returncode, 1)
            self.assertIn("resource_limit", result.stderr)
        for args in ((), (self.elf, self.elf)):
            result = self.run_cli(*args)
            self.assertEqual(result.returncode, 2)
            self.assertEqual(result.stdout, "")
            self.assertIn("Usage:", result.stderr)

    def test_fixture_path_is_required(self):
        for value in (None, str(self.build / "missing-serial-fixture.elf")):
            env = dict(self.env)
            if value is None:
                env.pop("REEMOTION_TEST_ELF", None)
            else:
                env["REEMOTION_TEST_ELF"] = value
            result = subprocess.run(
                [str(self.tests), "--test-case=Real PS2DEV serial image*", "--no-colors"],
                env=env, capture_output=True, text=True, timeout=20)
            self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)


class EeDecodeTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tests, cls.cli, cls.info = FIXTURES.decode_tests, FIXTURES.disasm, FIXTURES.elf_info
        cls.elf, cls.env = FIXTURES.elf, FIXTURES.env
        cls.stub_bytes, cls.stub_object = FIXTURES.stub_bytes, FIXTURES.stub_object
        cls.metadata = FIXTURES.metadata

    def run_cli(self, *args):
        return subprocess.run([str(self.cli), *map(str, args)], env=self.env,
                              capture_output=True, text=True, timeout=20)

    def test_doctest(self):
        subprocess.run([str(self.tests), "--no-colors"], env=self.env, check=True, timeout=60)

    def test_cli_serial_and_path_with_spaces(self):
        result = self.run_cli(self.elf)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stderr, "")
        rows = [line.split(None, 2) for line in result.stdout.splitlines() if not line.startswith("#")]
        candidates = self.metadata["code_candidates"]
        self.assertEqual(len(rows), sum(c["size"] // 4 for c in candidates))
        self.assertEqual(int(rows[0][0], 16), candidates[0]["guest_address"])
        self.assertTrue(any(row[2].startswith("jal ") for row in rows))
        self.assertTrue(any(row[2] == "sll r0, r0, 0" for row in rows))
        with tempfile.TemporaryDirectory(prefix="EE fixture ") as directory:
            path = Path(directory) / "serial hello.elf"
            shutil.copyfile(self.elf, path)
            spaced = self.run_cli(path)
            self.assertEqual(spaced.returncode, 0, spaced.stderr)
            self.assertEqual(spaced.stdout, result.stdout)

    def test_cli_decode_diagnostics_and_continuation(self):
        candidate = self.metadata["code_candidates"][0]
        for word, category in ((0x48000000, "unsupported_encoding"),
                               (0x3c220000, "reserved_encoding")):
            data = bytearray(self.elf.read_bytes())
            struct.pack_into("<I", data, candidate["offset"], word)
            with tempfile.TemporaryDirectory() as directory:
                path = Path(directory) / "diagnostic.elf"
                path.write_bytes(data)
                result = self.run_cli(path)
                self.assertEqual(result.returncode, 1)
                self.assertIn(f".word 0x{word:08x}", result.stdout)
                self.assertIn(category, result.stderr)
                self.assertIn(f"0x{candidate['guest_address']:08x}", result.stderr)
                # A failed word must not stop inspection of later instructions.
                self.assertIn("jr r31", result.stdout)

    def test_cli_syscall_code20(self):
        candidate = self.metadata["code_candidates"][0]
        for word, text in ((0x0000000c, "syscall 0x00000000"),
                           (0x03ffffcc, "syscall 0x000fffff")):
            data = bytearray(self.elf.read_bytes())
            struct.pack_into("<I", data, candidate["offset"], word)
            with tempfile.TemporaryDirectory() as directory:
                path = Path(directory) / "syscall decode.elf"
                path.write_bytes(data)
                result = self.run_cli(path)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertEqual(result.stderr, "")
                self.assertIn(f"{word:08x}  {text}", result.stdout)

    def test_cli_trailing_bytes_and_missing_candidates(self):
        candidate = self.metadata["code_candidates"][0]
        header = self.metadata["header"]
        for tail in (1, 2, 3):
            data = bytearray(self.elf.read_bytes())
            at = header["section_offset"] + candidate["section_index"] * header["section_entry_size"]
            struct.pack_into("<I", data, at + 20, candidate["size"] - 4 + tail)
            with tempfile.TemporaryDirectory() as directory:
                path = Path(directory) / "tail.elf"
                path.write_bytes(data)
                result = self.run_cli(path)
                self.assertEqual(result.returncode, 1)
                self.assertIn("truncated_input", result.stderr)
                self.assertIn(".byte ", result.stdout)
        data = bytearray(self.elf.read_bytes())
        struct.pack_into("<I", data, 32, 0)  # e_shoff
        struct.pack_into("<HHH", data, 46, 0, 0, 0)
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "no-sections.elf"
            path.write_bytes(data)
            result = self.run_cli(path)
            self.assertEqual(result.returncode, 1)
            self.assertEqual(result.stdout, "")
            self.assertIn("No executable-section", result.stderr)

    def test_cli_input_errors(self):
        for args in ((), (self.elf, self.elf)):
            result = self.run_cli(*args)
            self.assertEqual(result.returncode, 2)
            self.assertEqual(result.stdout, "")
            self.assertIn("Usage:", result.stderr)
        with tempfile.TemporaryDirectory() as directory:
            for path in (Path(directory) / "missing.elf", Path(directory) / "bad.elf"):
                if path.name == "bad.elf":
                    path.write_bytes(b"not an ELF")
                result = self.run_cli(path)
                self.assertEqual(result.returncode, 1)
                self.assertEqual(result.stdout, "")
                self.assertIn("file offset", result.stderr)
        # Object files remain test preparation inputs, not product-loader inputs.
        result = self.run_cli(self.stub_object)
        self.assertEqual(result.returncode, 1)
        self.assertIn("unsupported", result.stderr)

    def test_fixture_paths_are_required(self):
        for name, case in (("REEMOTION_TEST_EE_STUB_BYTES", "PS2DEV assembly stub*"),
                           ("REEMOTION_TEST_ELF", "Real PS2DEV serial decoder*")):
            for value in (None, str(self.elf.parent / "missing-fixture")):
                env = dict(self.env)
                if value is None:
                    env.pop(name, None)
                else:
                    env[name] = value
                result = subprocess.run([str(self.tests), f"--test-case={case}", "--no-colors"],
                                        env=env, capture_output=True, text=True, timeout=20)
                self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)


class Ps2IrTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tests, cls.cli, cls.info = FIXTURES.ir_tests, FIXTURES.ir_tool, FIXTURES.elf_info
        cls.elf, cls.env, cls.metadata = FIXTURES.elf, FIXTURES.env, FIXTURES.metadata

    def run_cli(self, *args):
        return subprocess.run([str(self.cli), *map(str, args)], capture_output=True, text=True,
                              env=self.env, timeout=20)

    def test_graphical_hello_frontend(self):
        directory = FIXTURES.graphical_elf.parent
        binary = directory / "hello.ps2ir"
        text = directory / "hello.ir"
        result = subprocess.run([str(FIXTURES.ir_tool), str(FIXTURES.graphical_elf),
                                 "--no-data", "--emit-binary", str(binary),
                                 "--output", str(text)], env=self.env,
                                capture_output=True, text=True, timeout=120)
        self.assertEqual(result.returncode, 0, result.stderr)
        listing = text.read_text()
        for mnemonic in ("bc0f", "bc0t", "madd", "plzcw", "pmfhl.lw", "teq"):
            self.assertIn(mnemonic, listing)
        self.assertTrue(binary.is_file())

    def test_doctest(self):
        subprocess.run([str(self.tests), "--no-colors"], env=self.env, check=True, timeout=60)

    def test_cli_json_and_binary(self):
        with tempfile.TemporaryDirectory(prefix="IR fixture ") as directory:
            output = Path(directory) / "serial module.ps2ir"
            result = self.run_cli(self.elf, "--format", "json", "--emit-binary", output)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stderr, "")
            module = json.loads(result.stdout)
            self.assertEqual(module["entry_pc"], self.metadata["header"]["entry"])
            self.assertEqual(len(module["instructions"]), sum(c["size"] // 4 for c in self.metadata["code_candidates"]))
            self.assertEqual(len({i["opcode_id"] for i in module["instructions"]}), 14)
            self.assertTrue(any(b["first_guest_pc"] == module["entry_pc"] for b in module["blocks"]))
            binary = output.read_bytes()
            self.assertEqual(binary[:8], b"REPS2IR\0")
            self.assertEqual(struct.unpack_from("<Q", binary, 16)[0], len(binary))
            self.assertEqual(struct.unpack_from("<I", binary, 52)[0], len(module["instructions"]))
            # Rebuild the initialized-byte image independently from ELF inspection metadata.
            original = self.elf.read_bytes()
            image = b"".join(original[p["offset"]:p["offset"] + p["file_size"]]
                             for p in self.metadata["program_headers"] if p["type"] == 1)
            self.assertEqual(module["source_image_bytes"], len(image))
            for span in module["source_spans"]:
                raw = image[span["image_offset"]:span["image_offset"] + span["byte_count"]]
                self.assertEqual(span["crc32c"], crc32c(raw))
            spaced = Path(directory) / "serial hello.elf"
            spaced.write_bytes(original)
            self.assertEqual(json.loads(self.run_cli(spaced, "--format", "json").stdout), module)
            # An output alias must not destroy the input executable.
            rejected = self.run_cli(spaced, "--output", spaced)
            self.assertEqual(rejected.returncode, 1)
            self.assertEqual(spaced.read_bytes(), original)

    def test_cli_text_output(self):
        result = self.run_cli(self.elf)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stderr, "")
        self.assertIn("; ReEmotion PS2 IR text v3", result.stdout)
        self.assertIn("module @m1 [unit=ee", result.stdout)
        self.assertIn("block %b1", result.stdout)
        self.assertIn("ee.lw gpr.r2:i64, gpr.r3:i64, simm16(0)", result.stdout)
        self.assertIn("ee.jal target32(0x00100000)", result.stdout)
        self.assertEqual(sum(line.startswith("    ee.") for line in result.stdout.splitlines()),
                         sum(c["size"] // 4 for c in self.metadata["code_candidates"]))
        self.assertEqual(self.run_cli(self.elf, "--format", "text").stdout, result.stdout)
        with tempfile.TemporaryDirectory(prefix="IR text ") as directory:
            path = Path(directory) / "serial module.ir"
            written = self.run_cli(self.elf, "--output", path)
            self.assertEqual(written.returncode, 0, written.stderr)
            self.assertEqual(written.stdout, "")
            self.assertEqual(path.read_text(), result.stdout)
            duplicate = self.run_cli(self.elf, "--output", path, "--emit-binary", path)
            self.assertEqual(duplicate.returncode, 1)
            self.assertEqual(path.read_text(), result.stdout)

    def test_syscall_ir_roundtrip_and_inspection(self):
        candidate = self.metadata["code_candidates"][0]
        for word, code in ((0x0000000c, 0), (0x03ffffcc, 0xfffff)):
            with tempfile.TemporaryDirectory(prefix="Syscall IR ") as directory:
                source = Path(directory) / "syscall source.elf"
                data = bytearray(self.elf.read_bytes())
                struct.pack_into("<I", data, candidate["offset"], word)
                source.write_bytes(data)
                binary = Path(directory) / "syscall module.ps2ir"
                result = self.run_cli(source, "--format", "json", "--emit-binary", binary)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertEqual(result.stderr, "")
                module = json.loads(result.stdout)
                instruction = next(i for i in module["instructions"]
                                   if i["guest_pc"] == candidate["guest_address"])
                self.assertEqual(instruction["opcode_id"], 0x0100006a)
                self.assertEqual(instruction["mnemonic"], "syscall")
                self.assertEqual(instruction["source_encoding"], word)
                self.assertEqual(instruction["cost_key"], 4)
                self.assertEqual(instruction["operands"], [dict(
                    kind=3, bank=0, index=0, width=20, lane_mask=0, value=code)])
                source.unlink()
                loaded = self.run_cli("--load-ir", binary, "--format", "json")
                self.assertEqual(loaded.returncode, 0, loaded.stderr)
                self.assertEqual(json.loads(loaded.stdout), module)
                text = self.run_cli("--load-ir", binary)
                self.assertEqual(text.returncode, 0, text.stderr)
                self.assertIn(f"ee.syscall uimm20({code}) [pc=0x{candidate['guest_address']:08x}, "
                              f"word=0x{word:08x}, cost=4]", text.stdout)
                repeated = Path(directory) / "repeated.ps2ir"
                rewritten = self.run_cli("--load-ir", binary, "--emit-binary", repeated)
                self.assertEqual(rewritten.returncode, 0, rewritten.stderr)
                self.assertEqual(repeated.read_bytes(), binary.read_bytes())

    def test_ir_is_independent_of_original_elf(self):
        with tempfile.TemporaryDirectory(prefix="Standalone IR ") as directory:
            source = Path(directory) / "temporary source.elf"
            source.write_bytes(self.elf.read_bytes())
            binary = Path(directory) / "standalone.ps2ir"
            created = self.run_cli(source, "--format", "json", "--emit-binary", binary)
            self.assertEqual(created.returncode, 0, created.stderr)
            expected = json.loads(created.stdout)
            source.unlink()
            self.assertFalse(source.exists())
            loaded = self.run_cli("--load-ir", binary, "--format", "json")
            self.assertEqual(loaded.returncode, 0, loaded.stderr)
            self.assertEqual(json.loads(loaded.stdout), expected)
            text = self.run_cli("--load-ir", binary)
            self.assertEqual(text.returncode, 0, text.stderr)
            self.assertIn(r'Hello ReEmotion!\r\n\x00', text.stdout)
            self.assertIn("zero_fill=", text.stdout)
            image = bytes.fromhex(expected["image_data_hex"])
            self.assertIn(b"Hello ReEmotion!\r\n\0", image)
            self.assertTrue(any(r["memory_size"] - r["byte_count"] >= 16384 for r in expected["image_regions"]))
            repeated = Path(directory) / "repeated.ps2ir"
            result = self.run_cli("--load-ir", binary, "--emit-binary", repeated)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(repeated.read_bytes(), binary.read_bytes())
            # Data corruption, not just changed instructions, must be detected.
            data = bytearray(binary.read_bytes())
            data[data.find(b"Hello ReEmotion!")] ^= 1
            binary.write_bytes(data)
            result = self.run_cli("--load-ir", binary)
            self.assertEqual(result.returncode, 1)
            self.assertEqual(result.stdout, "")
            self.assertIn("source_mismatch", result.stderr)



    def test_cli_failures(self):
        for args in ((), ("--bios", "removed.bin"), (self.elf, "--code-range", "0:4"),
                     (self.elf, "--unknown"), (self.elf, "--jobs", "2"), (self.elf, "--wrong", "file"),
                     (self.elf, "--format", "yaml"), (self.elf, "--format", "text", "--format", "json")):
            result = self.run_cli(*args)
            self.assertEqual(result.returncode, 2)
            self.assertIn("Usage:", result.stderr)
        candidate = self.metadata["code_candidates"][0]
        original = self.elf.read_bytes()
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "unsupported.elf"
            data = bytearray(original)
            struct.pack_into("<I", data, candidate["offset"], 0x48000000)
            path.write_bytes(data)
            result = self.run_cli(path)
            self.assertEqual(result.returncode, 1)
            self.assertEqual(result.stdout, "")
            self.assertIn("unsupported", result.stderr)
            result = self.run_cli(Path(directory) / "missing.elf")
            self.assertEqual(result.returncode, 1)
            self.assertIn("io", result.stderr)
            result = self.run_cli(self.elf, "--output", Path(directory) / "missing-dir/module.ir")
            self.assertEqual(result.returncode, 1)
            self.assertEqual(result.stdout, "")

    def test_fixture_path_is_required(self):
        for value in (None, str(self.elf.parent / "missing-IR-fixture.elf")):
            env = dict(self.env)
            if value is None:
                env.pop("REEMOTION_TEST_ELF", None)
            else:
                env["REEMOTION_TEST_ELF"] = value
            result = subprocess.run([str(self.tests), "--test-case=Real PS2DEV serial IR*", "--no-colors"],
                                    env=env, capture_output=True, text=True, timeout=20)
            self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)



class AotParallelTests(unittest.TestCase):
    def test_doctest(self):
        subprocess.run([str(FIXTURES.aot_parallel_tests), "--no-colors"],
                       env=FIXTURES.env, check=True, timeout=180)


class SharedTemplateTests(unittest.TestCase):
    def test_explicit_host_targets(self):
        directory = FIXTURES.build / "doc" / "host-targets"
        directory.mkdir(parents=True, exist_ok=True)
        for target, machine in (("x86_64", 62), ("aarch64", 183)):
            mode = "O3"
            text = directory / f"serial.{target}.{mode}.ll"
            obj = directory / f"serial.{target}.{mode}.o"
            for emit, output in (("llvm", text), ("obj", obj)):
                result = subprocess.run(fixture_compiler_command([
                    str(FIXTURES.lower_tool), str(FIXTURES.ps2ir),
                    "--target", target, "--opt", mode, "--emit", emit,
                    "--output", str(output)]), env=FIXTURES.env,
                    capture_output=True, text=True, timeout=60)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertEqual(result.stdout, "")
            subprocess.run([str(FIXTURES.llvm_opt), "-passes=verify",
                            "-disable-output", str(text)],
                           check=True, timeout=30)
            self.assertEqual(struct.unpack_from("<H", obj.read_bytes(), 18)[0], machine)
        for args in (("--target", "unknown"), ("--target",),
                     ("--target", "x86_64", "--target", "aarch64")):
            result = subprocess.run(fixture_compiler_command([str(FIXTURES.lower_tool), str(FIXTURES.ps2ir), *args]),
                                    env=FIXTURES.env, capture_output=True, text=True, timeout=20)
            self.assertEqual(result.returncode, 2)
            self.assertEqual(result.stdout, "")

    def test_embedded_template_matches_generated_bitcode(self):
        data = FIXTURES.ee_stub_bitcode.read_bytes()
        header = FIXTURES.ee_stub_header.read_text()
        array, length = header.split("};", 1)
        embedded = bytes(int(value, 16) for value in re.findall(r"0x([0-9a-fA-F]{2})", array))
        self.assertEqual(embedded, data)
        self.assertEqual(data[:4], b"BC\xc0\xde")
        self.assertIn(f"reemotion_ee_stub_bitcode_len = {len(data)};", length)
        subprocess.run([str(FIXTURES.llvm_opt), "-passes=verify", "-disable-output", str(FIXTURES.ee_stub_bitcode)],
                       check=True, capture_output=True, text=True, timeout=30)


class LlvmLoweringTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.cli, cls.tests = FIXTURES.lower_tool, FIXTURES.lowering_tests
        cls.opt, cls.env = FIXTURES.llvm_opt, FIXTURES.env
        cls.ir, cls.build = FIXTURES.ps2ir, FIXTURES.build

    def run_cli(self, *args, timeout=60):
        return subprocess.run(fixture_compiler_command([str(self.cli), *map(str, args)]), env=self.env,
                              capture_output=True, text=True, timeout=timeout)

    def test_doctest(self):
        subprocess.run([str(self.tests), "--no-colors"], env=self.env, check=True, timeout=600)
        check_vu_package_outputs(self)

    def test_separate_llvm_modules(self):
        with tempfile.TemporaryDirectory(prefix="Separate LLVM modules ") as directory:
            source = Path(directory) / "independent input.ps2ir"
            source.write_bytes(self.ir.read_bytes())
            for view in ("aot-llvm", "stub-llvm"):
                mode = "O3"
                path = Path(directory) / f"{view} {mode}.ll"
                result = self.run_cli(source, "--emit", view, "--opt", mode,
                                      "--output", path)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertEqual(result.stdout, "")
                text = path.read_text()
                definitions = re.findall(r"^define .*?@([^ (]+)\(", text, re.MULTILINE)
                if view == "aot-llvm":
                    self.assertEqual(definitions, ["reemotion_lowered_m1"])
                    self.assertIn("Hello ReEmotion!", text)
                    self.assertIn("!reemotion.regions", text)
                    self.assertRegex(text, r"declare(?: dso_local)? i32 @reemotion_stub_")
                else:
                    self.assertTrue(definitions)
                    self.assertNotIn("reemotion_lowered_m1", text)
                    self.assertNotIn("reemotion_image_m1", text)
                    self.assertNotIn("!reemotion.regions", text)
                subprocess.run([str(self.opt), "-passes=verify", "-disable-output", str(path)],
                               check=True, capture_output=True, text=True, timeout=30)
                result = self.run_cli(source, "--emit", view, "--output", source)
                self.assertEqual(result.returncode, 1)
                self.assertEqual(source.read_bytes(), self.ir.read_bytes())
            vu_ir = FIXTURES.vu0_elf.parent / "vu0.ps2ir"
            for selection in ("--vu-only", "--include-vu"):
                for view in ("aot-llvm", "stub-llvm"):
                    result = self.run_cli(vu_ir, selection, "--emit", view, "--opt", "O3", timeout=120)
                    self.assertEqual(result.returncode, 0, result.stderr)
                    path = Path(directory) / f"{selection} {view}.ll"
                    path.write_text(result.stdout)
                    definitions = re.findall(r"^define .*?@([^ (]+)\(", result.stdout, re.MULTILINE)
                    if view == "aot-llvm":
                        self.assertTrue(any(name.startswith("reemotion_vu0_m") for name in definitions))
                        self.assertTrue(all(name.startswith(("reemotion_vu0_m", "reemotion_lowered_m"))
                                            for name in definitions))
                    else:
                        self.assertFalse(any(name.startswith(("reemotion_vu0_m", "reemotion_lowered_m"))
                                             for name in definitions))
                    subprocess.run([str(self.opt), "-passes=verify", "-disable-output", str(path)],
                                   check=True, capture_output=True, text=True, timeout=30)

    def test_final_thinlto_llvm(self):
        with tempfile.TemporaryDirectory(prefix="Final ThinLTO IR ") as directory:
            destination = Path(directory) / "optimized modules"
            args = (self.ir, "--emit", "thinlto-llvm", "--opt", "O3",
                    "--iop-irx", FIXTURES.iop_irx, "--output", destination)
            result = self.run_cli(*args, "--threads", "1")
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stdout, "")
            members = (destination / "modules.list").read_text().splitlines()
            self.assertEqual(members[0], "REEMOTION-THINLTO-LLVM-1")
            self.assertGreaterEqual(len(members), 4)  # helper, EE and IOP domains
            self.assertEqual(members[1:], [f"unit-{i}.ll" for i in range(len(members) - 1)])
            modules = []
            for member in members[1:]:
                path = destination / member
                modules.append(path.read_text())
                subprocess.run([str(self.opt), "-passes=verify", "-disable-output", str(path)],
                               check=True, capture_output=True, text=True, timeout=30)
            self.assertFalse(list(destination.glob("*.o")))
            self.assertEqual(sum('section ".reemotion.guest"' in text for text in modules), 1)
            definitions = "\n".join(modules)
            self.assertRegex(definitions, r"define [^\n]*@reemotion_lowered_m1\(")
            self.assertRegex(definitions, r"define [^\n]*@reemotion_iop_m1_native_v1\(")
            self.assertNotRegex(definitions, r"call [^\n]*@reemotion_marker_(?:quota|syscall)_v1")
            # A new output set replaces its complete predecessor, preserving
            # unrelated caller files and existing modules on failed publication.
            saved = {p.name: p.read_bytes() for p in destination.iterdir()}
            result = self.run_cli(*args, "--threads", "2")
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual({p.name: p.read_bytes() for p in destination.iterdir()}, saved)
            unrelated = destination / "keep.txt"
            unrelated.write_text("caller data")
            result = self.run_cli(*args)
            self.assertEqual(result.returncode, 1)
            self.assertEqual(unrelated.read_text(), "caller data")
            self.assertTrue(all((destination / name).read_bytes() == data for name, data in saved.items()))
            result = self.run_cli(self.ir, "--emit", "thinlto-llvm", "--output", self.ir)
            self.assertEqual(result.returncode, 1)
            for extra in ((), ("--vu-only",), ("--emit", "obj")):
                result = self.run_cli(self.ir, "--emit", "thinlto-llvm", *extra)
                self.assertEqual(result.returncode, 2)

    def test_compilation_threads_arguments(self):
        with tempfile.TemporaryDirectory(prefix="Compiler threads ") as directory:
            output = Path(directory) / "objects"
            for arguments in (("--threads",), ("--threads", "-1"),
                              ("--threads", "abc"), ("--threads", "2x"),
                              ("--threads", "4294967296"),
                              ("--threads", "1", "--threads", "2")):
                result = self.run_cli(self.ir, "--emit", "objects", "--output", output,
                                      *arguments)
                self.assertEqual(result.returncode, 2, result.stderr)
                self.assertFalse(output.exists())
            for view in ("llvm", "aot-llvm", "stub-llvm"):
                result = self.run_cli(self.ir, "--emit", view, "--threads", "2")
                self.assertEqual(result.returncode, 2)
            # Zero uses the automatic physical-core policy; bytes stay ordered.
            result = self.run_cli(self.ir, "--emit", "objects", "--opt", "O3",
                                  "--threads", "0", "--output", output)
            self.assertEqual(result.returncode, 0, result.stderr)
            saved = {p.name: p.read_bytes() for p in output.iterdir()}
            result = self.run_cli(self.ir, "--emit", "objects", "--opt", "O3",
                                  "--threads", "1", "--output", output)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual({p.name: p.read_bytes() for p in output.iterdir()}, saved)

    def test_serial_independent_input(self):
        with tempfile.TemporaryDirectory(prefix="LLVM lowering ") as directory:
            source = Path(directory) / "standalone module.ps2ir"
            source.write_bytes(self.ir.read_bytes())
            # This directory contains no PS2 ELF or external initialization image.
            mode = "O3"
            result = self.run_cli(source, "--opt", mode)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stderr, "")
            self.assertTrue(any(line.startswith("define ") and "i32 @reemotion_lowered_m1(" in line
                                for line in result.stdout.splitlines()), "Missing lowered entry")
            self.assertIn("Hello ReEmotion!", result.stdout)
            self.assertIn("!reemotion.instructions", result.stdout)
            self.assertIn("transitional-lowering-v6", result.stdout)
            self.assertIn("native-signature17", result.stdout)
            self.assertIn("@reemotion_ee_clock_v2", result.stdout)
            path = Path(directory) / f"serial {mode}.ll"
            path.write_text(result.stdout)
            subprocess.run([str(self.opt), "-passes=verify", "-disable-output", str(path)],
                           check=True, capture_output=True, text=True, timeout=30)
            self.assertNotIn("gpr_slot_", result.stdout)
            default = self.run_cli(source)
            self.assertEqual(default.stdout, self.run_cli(source, "--opt", "ssa").stdout)

    def test_fp_profile_selection_and_packaged_fallback(self):
        with tempfile.TemporaryDirectory(prefix="COP1 precision ") as directory:
            directory = Path(directory)
            for profile, profile_id, name in (
                    ("compatible", 1, "ee-cop1-host-saturating-v1"),
                    ("fast", 2, "ee-cop1-host-nearest-v1"),
                    ("accurate", 3, "ee-cop1-guard-truncating-v1")):
                result = self.run_cli(self.ir, "--fp-profile", profile, "--opt", "O3")
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertIn(name, result.stdout)
                llvm = directory / f"{profile}.ll"
                llvm.write_text(result.stdout)
                subprocess.run([str(self.opt), "-passes=verify", "-disable-output", str(llvm)],
                               capture_output=True, text=True, check=True, timeout=30)
                obj, package = directory / f"{profile}.o", directory / f"{profile}.elf"
                result = self.run_cli(self.ir, "--fp-profile", profile, "--opt", "O3",
                                      "--emit", "obj", "--output", obj)
                self.assertEqual(result.returncode, 0, result.stderr)
                _, sections = host_sections(obj)
                blob = sections[".reemotion.guest"]["data"]
                self.assertNotIn(".reemotion.ir", sections)
                self.assertEqual(struct.unpack_from("<I", blob, 24)[0], profile_id)
                subprocess.run([str(FIXTURES.link_tool), str(obj), "--output", str(package)],
                               capture_output=True, check=True, timeout=30)
                for engine in ("auto", "interpreter"):
                    result = subprocess.run([str(FIXTURES.run_tool), str(package), "--engine", engine],
                                            capture_output=True, env=self.env, timeout=20)
                    self.assertEqual(result.returncode, 0, result.stderr)
                    self.assertEqual(result.stdout, b"Hello ReEmotion!\r\n")
                    self.assertEqual(result.stderr, b"")

    def test_output_file_and_aliases(self):
        with tempfile.TemporaryDirectory(prefix="LLVM output ") as directory:
            source = Path(directory) / "input.ps2ir"
            source.write_bytes(self.ir.read_bytes())
            output = Path(directory) / "module.ll"
            result = self.run_cli(source, "--output", output)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stdout, "")
            self.assertEqual(output.read_text(), self.run_cli(source).stdout)
            alias = Path(directory) / "alias.ps2ir"
            alias.symlink_to(source)
            hardlink = Path(directory) / "hardlink.ps2ir"
            hardlink.hardlink_to(source)
            for destination in (source, alias, hardlink):
                result = self.run_cli(source, "--output", destination)
                self.assertEqual(result.returncode, 1)
                self.assertEqual(result.stdout, "")
                self.assertEqual(source.read_bytes(), self.ir.read_bytes())
            result = self.run_cli(source, "--output", Path(directory) / "missing/module.ll")
            self.assertEqual(result.returncode, 1)
            self.assertEqual(result.stdout, "")

    def test_cli_errors(self):
        for args in ((), ("--opt",), ("",), (self.ir, "--unknown"), (self.ir, "--opt", "O4"),
                     (self.ir, "--profiling", "--profiling"),
                     (self.ir, "--vu-only", "--profiling"),
                     (self.ir, "--emit", "unknown"), (self.ir, "--vu-only", "--jobs", "2"),
                     (self.ir, "--emit", "aot-llvm", "--emit", "stub-llvm"),
                     (self.ir, "--emit"),
                     (self.ir, "--opt", "none", "--opt", "ssa"),
                     (self.ir, "--fp-profile", "unknown"),
                     (self.ir, "--fp-profile", "fast", "--fp-profile", "accurate"),
                     (self.ir, "--output", ""), (self.ir, "--output", "a", "--output", "b")):
            result = self.run_cli(*args)
            self.assertEqual(result.returncode, 2)
            self.assertEqual(result.stdout, "")
            self.assertIn("Usage:", result.stderr)
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "bad.ps2ir"
            path.write_bytes(b"REPS2IR")
            result = self.run_cli(path)
            self.assertEqual(result.returncode, 1)
            self.assertEqual(result.stdout, "")
            self.assertIn("bounds", result.stderr)
            result = self.run_cli(Path(directory) / "missing.ps2ir")
            self.assertEqual(result.returncode, 1)
            self.assertIn("io", result.stderr)

    def test_fixture_path_is_required(self):
        env = dict(self.env)
        env.pop("REEMOTION_TEST_ELF", None)
        result = subprocess.run([str(self.tests), "--test-case=Real PS2DEV serial module*", "--no-colors"],
                                env=env, capture_output=True, text=True, timeout=30)
        self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)



def host_sections(path):
    """Inspection of known-good generated artifacts; malformed parsing lives in C++."""
    data = path.read_bytes()
    table = struct.unpack_from("<Q", data, 40)[0]
    count, names_index = struct.unpack_from("<HH", data, 60)
    records = [struct.unpack_from("<IIQQQQIIQQ", data, table + 64*i) for i in range(count)]
    names = records[names_index]
    strings = data[names[4]:names[4]+names[5]]
    sections = {}
    for r in records[1:]:
        name = strings[r[0]:].split(b"\0", 1)[0].decode()
        sections[name] = dict(type=r[1], flags=r[2], address=r[3], offset=r[4], size=r[5],
                              data=data[r[4]:r[4]+r[5]])
    return data, sections


class HostLinkerUnitTests(unittest.TestCase):
    def test_doctest(self):
        subprocess.run([str(FIXTURES.link_tests), "--no-colors"], check=True, timeout=60)


class HostPackageTests(unittest.TestCase):
    def test_unified_aot_commands(self):
        binary = FIXTURES.aot_tool
        for alias in (FIXTURES.ir_tool, FIXTURES.lower_tool, FIXTURES.link_tool):
            self.assertTrue(alias.is_symlink())
            self.assertTrue(os.path.samefile(binary, alias))
        def invoke(*args):
            return subprocess.run([str(binary), *map(str, args)], env=FIXTURES.env,
                                  capture_output=True, text=True, timeout=60)
        help_result = invoke("--help")
        self.assertEqual(help_result.returncode, 0, help_result.stderr)
        self.assertIn("<ir|lower|link>", help_result.stdout)
        for arguments in ((), ("missing",), ("lower",), ("link",)):
            result = invoke(*arguments)
            self.assertEqual(result.returncode, 2, result.stderr)
            self.assertEqual(result.stdout, "")
        with tempfile.TemporaryDirectory(prefix="Unified AOT commands ") as directory:
            directory = Path(directory)
            module, obj, package = (directory / name for name in
                                    ("serial module.ps2ir", "serial object.o", "serial package.elf"))
            result = invoke("ir", FIXTURES.elf, "--no-data", "--emit-binary", module)
            self.assertEqual(result.returncode, 0, result.stderr)
            alias = subprocess.run([str(FIXTURES.ir_tool), str(FIXTURES.elf), "--no-data"],
                                   env=FIXTURES.env, capture_output=True, text=True, timeout=30)
            self.assertEqual(alias.returncode, 0, alias.stderr)
            self.assertEqual(result.stdout, alias.stdout)
            result = invoke("lower", module, "--opt", "O3", "--emit", "obj", "--output", obj)
            self.assertEqual(result.returncode, 0, result.stderr)
            result = invoke("link", obj, "--output", package)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(package.read_bytes(), Path(FIXTURES.env["REEMOTION_TEST_HOST_ELF"]).read_bytes())
            objects = directory / "serial objects"
            result = invoke("lower", module, "--opt", "O3", "--emit", "objects", "--output", objects)
            self.assertEqual(result.returncode, 0, result.stderr)
            members = (objects / "objects.list").read_text().splitlines()
            self.assertEqual(members[0], "REEMOTION-OBJECTS-1")
            self.assertGreater(len(members), 2)
            self.assertEqual(len(set(members[1:])), len(members) - 1)
            self.assertTrue(all((objects / member).is_file() for member in members[1:]))
            split_package = directory / "split package.elf"
            result = invoke("link", objects, "--output", split_package)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(split_package.read_bytes(), package.read_bytes())
            # Rebuilding publishes a complete replacement; invalid manifests
            # must never overwrite a previously successful package.
            result = invoke("lower", module, "--opt", "O3", "--emit", "objects", "--output", objects)
            self.assertEqual(result.returncode, 0, result.stderr)
            original_package = split_package.read_bytes()
            manifest = (objects / "objects.list").read_bytes()
            result = invoke("link", objects, "--output", objects / "objects.list")
            self.assertEqual(result.returncode, 1)
            self.assertEqual((objects / "objects.list").read_bytes(), manifest)
            unrelated = objects / "keep.txt"
            unrelated.write_text("caller-owned data")
            result = invoke("lower", module, "--opt", "O3", "--emit", "objects", "--output", objects)
            self.assertEqual(result.returncode, 1)
            self.assertEqual(unrelated.read_text(), "caller-owned data")
            self.assertEqual((objects / "objects.list").read_bytes(), manifest)
            unrelated.unlink()
            (objects / "objects.list").write_text("REEMOTION-OBJECTS-1\n../outside.o\n")
            result = invoke("link", objects, "--output", split_package)
            self.assertEqual(result.returncode, 1)
            self.assertEqual(split_package.read_bytes(), original_package)
            # Relocated aliases must still dispatch using their basename.
            renamed = directory / "reemotion-link"
            renamed.symlink_to(binary)
            result = subprocess.run([str(renamed), str(obj), "--output", str(directory / "alias.elf")],
                                    env=FIXTURES.env, capture_output=True, text=True, timeout=30)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual((directory / "alias.elf").read_bytes(), package.read_bytes())

    def run_link(self, *args):
        return subprocess.run([str(FIXTURES.link_tool), *map(str, args)], capture_output=True,
                              text=True, env=FIXTURES.env, timeout=60)

    def test_serial_package_and_guest_initialization(self):
        package = FIXTURES.elf.parent / "serial.host.elf"
        obj = FIXTURES.elf.parent / "serial.O3.o"
        data, sections = host_sections(package)
        self.assertEqual(struct.unpack_from("<HH", data, 16), (3, 62))
        phoff = struct.unpack_from("<Q", data, 32)[0]
        phnum = struct.unpack_from("<H", data, 56)[0]
        ph = [struct.unpack_from("<IIQQQQQQ", data, phoff+56*i) for i in range(phnum)]
        self.assertEqual([r[1] for r in ph if r[0] == 1], [4, 5, 6])
        self.assertFalse(any(r[0] in (2, 3) for r in ph))  # no dynamic table/interpreter
        for r in ph:
            if r[0] == 1:
                self.assertEqual(r[2] % 4096, 0)
                self.assertEqual(r[3] % 4096, 0)
        note = next(r for r in ph if r[0] == 4)
        n = note[2]
        self.assertEqual(struct.unpack_from("<III", data, n), (10, 32, 0x52454d01))
        self.assertEqual(data[n+12:n+22], b"ReEmotion\0")
        desc = n+24
        self.assertEqual(data[desc:desc+8], b"REMPKG\0\0")
        self.assertEqual(struct.unpack_from("<HH", data, desc+8), (3, 29))
        manifest, length = struct.unpack_from("<QQ", data, desc+16)
        self.assertEqual(length, 248)
        self.assertEqual(data[manifest:manifest+8], b"REMLINK\0")
        self.assertEqual(struct.unpack_from("<IIII", data, manifest+16), (2, 17, 1, 3))
        native, native_size, guest_va, guest_size, imports = struct.unpack_from("<QQQQQ", data, manifest+40)
        self.assertEqual(native, struct.unpack_from("<Q", data, 24)[0])
        self.assertGreater(native_size, 0)
        self.assertEqual(data[guest_va:guest_va+8], b"REMGINIT")
        self.assertNotIn(".reemotion.ir", sections)
        self.assertIn(b"Hello ReEmotion!\r\n\0", data[guest_va:guest_va+guest_size])
        count, stride = struct.unpack_from("<II", data, manifest+80)
        self.assertEqual((count, stride), (4, 64))
        names_va, names_size = struct.unpack_from("<QQ", data, manifest+104)
        names = data[names_va:names_va+names_size]
        imports_found = set()
        for i in range(count):
            r = imports+i*stride
            name_offset, signature, version, view, context, flags = struct.unpack_from("<IIIIII", data, r)
            name = names[name_offset:].split(b"\0", 1)[0].decode()
            imports_found.add(name)
            expected_contracts = {
                "reemotion_mmio_read_v1": (5, 0x10000, 3, 0, 1),
                "reemotion_mmio_write_v1": (6, 0x10000, 3, 0, 1),
                "reemotion_hle_kexit_v1": (20, 0x10000, 0, 0, 1),
                "reemotion_ee_clock_v2": (18, 0x20000, 0, 0, 1),
            }
            self.assertEqual((signature, version, view, context, flags), expected_contracts[name])
            slot, thunk = struct.unpack_from("<QQ", data, r+24)
            self.assertEqual(data[slot:slot+8], b"\0"*8)
            self.assertEqual(data[thunk:thunk+2], b"\xff\x25")
            self.assertEqual(thunk+6+struct.unpack_from("<i", data, thunk+2)[0], slot)
        self.assertEqual(imports_found, {"reemotion_mmio_read_v1", "reemotion_mmio_write_v1", "reemotion_hle_kexit_v1", "reemotion_ee_clock_v2"})
        _, obj_sections = host_sections(obj)
        self.assertEqual(obj_sections[".reemotion.guest"]["data"], data[guest_va:guest_va+guest_size])
        self.assertNotIn(".reemotion.ir", obj_sections)
        # The copied package runs alone; no original ELF or IR is supplied.
        with tempfile.TemporaryDirectory(prefix="Independent package ") as directory:
            independent = Path(directory) / "package.elf"
            independent.write_bytes(data)
            result = subprocess.run([str(FIXTURES.run_tool), str(independent), "--engine", "interpreter"],
                                    capture_output=True, env=FIXTURES.env, timeout=20)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stdout, b"Hello ReEmotion!\r\n")

    def test_tool_inspection_and_relocated_calls(self):
        directory = FIXTURES.elf.parent
        result = subprocess.run([str(FIXTURES.llvm_readelf), "--elf-output-style=GNU", "--file-header", "--program-headers", "--symbols", "--relocations", "--wide",
                                 str(directory/"serial.host.elf")], check=True, capture_output=True, text=True, timeout=30)
        self.assertEqual(result.stderr, "")
        self.assertIn("There are no relocations", result.stdout)
        undefined = [line.split()[-1] for line in result.stdout.splitlines() if " GLOBAL " in line and " UND " in line]
        self.assertEqual(set(undefined), {"reemotion_mmio_read_v1", "reemotion_mmio_write_v1", "reemotion_hle_kexit_v1", "reemotion_ee_clock_v2"})
        for name in ("memcpy", "memmove", "memset"):
            self.assertTrue(any(" HIDDEN " in line and line.split()[-1] == name for line in result.stdout.splitlines()))
        disassembly = subprocess.run([str(FIXTURES.llvm_objdump), "-d", str(directory/"serial.host.elf")],
                                     check=True, capture_output=True, text=True, timeout=30)
        self.assertEqual(disassembly.stderr, "")
        self.assertIn("<reemotion_lowered_m1>", disassembly.stdout)
        self.assertIn("<memcpy>", disassembly.stdout)
        self.assertIn(".reemotion.thunks", disassembly.stdout)

    def test_link_cli_paths_errors_and_atomic_output(self):
        original = (FIXTURES.elf.parent/"serial.O3.o").read_bytes()
        with tempfile.TemporaryDirectory(prefix="Offline linking ") as directory:
            source = Path(directory)/"input object.o"
            output = Path(directory)/"host package.elf"
            source.write_bytes(original)
            result = self.run_link(source, "--output", output)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stdout, "")
            self.assertEqual(output.read_bytes(), (FIXTURES.elf.parent/"serial.host.elf").read_bytes())
            alias = Path(directory)/"alias.o"; alias.symlink_to(source)
            hardlink = Path(directory)/"hardlink.o"; hardlink.hardlink_to(source)
            for path in (source, alias, hardlink):
                self.assertEqual(self.run_link(source, "--output", path).returncode, 1)
                self.assertEqual(source.read_bytes(), original)
            saved = output.read_bytes()
            source.write_bytes(b"bad ELF")
            result = self.run_link(source, "--output", output)
            self.assertEqual(result.returncode, 1)
            self.assertIn("file offset", result.stderr)
            self.assertEqual(output.read_bytes(), saved)
            source.write_bytes(original)
            self.assertEqual(self.run_link(source, "--output", Path(directory)/"missing/out.elf").returncode, 1)
            self.assertEqual(self.run_link(Path(directory)/"missing.o", "--output", output).returncode, 1)
            _, sec = host_sections(source)
            broken = bytearray(original)
            start = sec[".strtab"]["offset"]
            p = broken.index(b"reemotion_mmio_read_v1\0", start)
            broken[p] = ord("x");source.write_bytes(broken)
            result = self.run_link(source, "--output", output)
            self.assertEqual(result.returncode, 1)
            self.assertIn("Unknown Runtime import", result.stderr)
            self.assertEqual(output.read_bytes(), saved)
            self.assertFalse(list(Path(directory).glob("*.tmp-*")))
        for args in ((), ("input.o",), ("input.o", "--output", ""), ("input.o", "--wrong", "out.elf")):
            result = self.run_link(*args)
            self.assertEqual(result.returncode, 2)
            self.assertIn("Usage:", result.stderr)

    def test_object_cli_modes_and_error_paths(self):
        with tempfile.TemporaryDirectory(prefix="Object output ") as directory:
            output = Path(directory)/"serial object.o"
            mode = "O3"
            result = subprocess.run(fixture_compiler_command([str(FIXTURES.lower_tool), str(FIXTURES.ps2ir), "--emit", "obj", "--threads", "1", "--opt", mode, "--output", str(output)]),
                                    capture_output=True, text=True, timeout=60)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stdout, "")
            _, sections = host_sections(output)
            self.assertIn(".reemotion.guest", sections)
            self.assertNotIn(".reemotion.ir", sections)
            linked = self.run_link(output, "--output", Path(directory)/"serial.elf")
            self.assertEqual(linked.returncode, 0, linked.stderr)
            for args in (("--emit", "obj"), ("--emit", "bad"), ("--emit", "obj", "--emit", "llvm")):
                result = subprocess.run(fixture_compiler_command([str(FIXTURES.lower_tool), str(FIXTURES.ps2ir), *args]), capture_output=True, text=True, timeout=30)
                self.assertEqual(result.returncode, 2)
            saved = output.read_bytes()
            bad = Path(directory)/"bad.ps2ir"; bad.write_bytes(b"broken")
            result = subprocess.run(fixture_compiler_command([str(FIXTURES.lower_tool), str(bad), "--emit", "obj", "--threads", "1", "--output", str(output)]), capture_output=True, text=True, timeout=30)
            self.assertEqual(result.returncode, 1)
            self.assertEqual(output.read_bytes(), saved)
            result = subprocess.run(fixture_compiler_command([str(FIXTURES.lower_tool), str(FIXTURES.ps2ir), "--emit", "obj", "--threads", "1", "--output", str(FIXTURES.ps2ir)]), capture_output=True, text=True, timeout=30)
            self.assertEqual(result.returncode, 1)



def build_host(environment, config):
    subprocess.run([environment.cmake, "-S", str(environment.root), "-B", str(environment.build),
                    f"-DCMAKE_BUILD_TYPE={config}", "-DREEMOTION_BUILD_TESTS=ON",
                    "-DREEMOTION_ENABLE_PROFILING=ON"],
                   check=True, timeout=240)
    subprocess.run([environment.cmake, "--build", str(environment.build), "--config", config,
                    "--parallel", str(environment.jobs)], check=True, timeout=240)


def check_vu_package_outputs(case):
    # The C++ suite generates combined EE/VU packages through public APIs.
    directory = FIXTURES.vu0_elf.parent
    mode = "O3"
    subprocess.run([str(FIXTURES.llvm_opt), "-passes=verify", "-disable-output",
                    str(directory / f"control.{mode}.ll")], check=True, timeout=30)
    listing = subprocess.run([str(FIXTURES.llvm_readelf), "--elf-output-style=GNU", "--file-header", "--program-headers",
                              "--symbols", "--relocations", "--wide", str(directory / "control.host.elf")],
                             capture_output=True, text=True, check=True, timeout=30).stdout
    case.assertIn("reemotion_lowered_m1", listing)
    case.assertIn("reemotion_vu0_m1_b0_v7", listing)
    case.assertIn("There are no relocations", listing)
    (directory / "control.host.readelf.txt").write_text(listing)
    assembly = subprocess.run([str(FIXTURES.llvm_objdump), "--disassemble", str(directory / "control.host.elf")],
                              capture_output=True, text=True, check=True, timeout=30).stdout
    (directory / "control.host.asm").write_text(assembly)
    # --include-vu also works for a module with no discovered VU blocks.
    with tempfile.TemporaryDirectory(prefix="VU package CLI ") as temporary:
        output = Path(temporary) / "combined output.o"
        result = subprocess.run(fixture_compiler_command([str(FIXTURES.lower_tool), str(FIXTURES.ps2ir), "--include-vu",
                                 "--opt", "O3", "--emit", "obj", "--threads", "1", "--output", str(output)]),
                                capture_output=True, text=True, timeout=60)
        case.assertEqual(result.returncode, 0, result.stderr)
        case.assertEqual(result.stdout, "")
        _, sections = host_sections(output)
        case.assertIn(".reemotion.guest", sections)
        case.assertNotIn(".reemotion.ir", sections)
        for options in (("--include-vu", "--vu-only"), ("--include-vu", "--include-vu")):
            result = subprocess.run(fixture_compiler_command([str(FIXTURES.lower_tool), str(FIXTURES.ps2ir), *options]),
                                    capture_output=True, text=True, timeout=20)
            case.assertEqual(result.returncode, 2, result.stderr)
            case.assertEqual(result.stdout, "")


class NativeInfrastructureTests(unittest.TestCase):
    def test_supported_lowering(self):
        subprocess.run([str(FIXTURES.lowering_tests), "--no-colors"],
                       env=FIXTURES.env, check=True, timeout=600)
        check_vu_package_outputs(self)


class InterpreterTests(unittest.TestCase):
    def test_doctest(self):
        subprocess.run([str(FIXTURES.interpreter_tests), "--no-colors"],
                       env=FIXTURES.env, check=True, timeout=120)


class SerialRuntimeTests(unittest.TestCase):
    def test_doctest(self):
        subprocess.run([str(FIXTURES.runtime_tests), "--no-colors", "--duration=true"],
                       env=FIXTURES.env, check=True, timeout=240)


class HostApplicationTests(unittest.TestCase):
    def test_kernel_cycle_packet(self):
        sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
        from kernel_cycle_fixture import parse_packet, PACKET_BYTES
        identities = [0,1,2,3,4,6,7,8,16,17,18,19,20,21,22,24,25,26,27] + list(range(32,38)) + list(range(48,54))
        packet = bytearray(PACKET_BYTES)
        struct.pack_into('<8I',packet,0,0x4b435931,1,2,len(identities),32,0x2fe00524,0,0)
        # Independent captured window literals, with an opaque old-BIOS timer ID.
        windows = {0:25,1:41,2:89,3:61,4:193,7:25,8:55}
        for n,case in enumerate(identities):
            ticks = [windows.get(case,93)]*32
            struct.pack_into('<68I',packet,32+n*272,case,0,0,0x45000+n*8,*ticks,*([0]*32))
        parsed = parse_packet(packet,2)
        self.assertTrue(parsed['passed'])
        thread = next(r for r in parsed['rows'] if r['id']==8)
        self.assertEqual(thread['extra_over_empty_minimum'],30)
        self.assertEqual(thread['pcsx2_iop_call_path_cycles'],32)
        noisy = bytearray(packet)
        struct.pack_into('<I',noisy,32+identities.index(8)*272+16+31*4,155)
        value = next(r for r in parse_packet(noisy,2)['rows'] if r['id']==8)
        self.assertEqual(value['ticks'][-1],155)
        self.assertEqual(value['maximum'],155)
        self.assertEqual(value['minimum'],55)
        broken = bytearray(packet)
        struct.pack_into('<I',broken,32+4*272+16+31*4,194)
        self.assertFalse(parse_packet(broken,2)['passed'])
        for bad in [packet[:-1],packet+b'\0']:
            with self.assertRaises(ValueError): parse_packet(bad,2)
        with self.assertRaises(ValueError): parse_packet(packet,1)
        duplicate = bytearray(packet)
        struct.pack_into('<I',duplicate,32+272,0)
        with self.assertRaises(ValueError): parse_packet(duplicate,2)
        # Captured EE Count windows are not linear in NOP count: the reference
        # rounds block costs. Preserve the discrepancy without rejecting data.
        identities = [0,1,2,7,8,9,10,11,12,16,17,18,19,20,21,22]
        ee = bytearray(PACKET_BYTES)
        struct.pack_into('<8I',ee,0,0x4b435931,1,1,len(identities),32,9,0,0)
        for n,case in enumerate(identities):
            ticks = [{0:7,1:24,2:79,7:7}.get(case,74)]*32
            struct.pack_into('<68I',ee,32+n*272,case,0,0,0,*ticks,*([0]*32))
        parsed = parse_packet(ee,1)
        self.assertTrue(parsed['passed'])
        self.assertFalse(parsed['calibration'][0]['linear'])
        struct.pack_into('<I',ee,32+2*272+16+31*4,7)
        self.assertFalse(parse_packet(ee,1)['passed'])

    def test_window_lifecycle_and_input(self):
        env = dict(FIXTURES.env, SDL_VIDEODRIVER="dummy")
        subprocess.run([str(FIXTURES.host_application_tests), "--no-colors"],
                       env=env, check=True, timeout=30)

    def test_binary_profiling_reader(self):
        sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
        from reemotion_profiling import Profile, FormatError, summarize_accesses
        header = struct.Struct("<8sIIIIQQQQQ")
        record = struct.Struct("<IHHIIQQQQQQ")
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "trace.reprof"
            rows = [record.pack(1, 9, 4, 0x107c68, 0, 1, i, 0x40100c, 80, 0, 0)
                    for i in range(3)]
            path.write_bytes(header.pack(b"REPROF01", 1, 64, 64, 1, 1024, 3, 0, 0, (1 << 64) - 1) + b"".join(rows))
            profile = Profile(path)
            summary = summarize_accesses(profile)
            self.assertEqual(profile.header.records, 3)
            self.assertEqual(summary["sites"][0].count, 3)
            self.assertEqual(summary["sites"][0].repeated_previous, 2)
            self.assertEqual(summary["sites"][0].minimum, 0x40100c)
            with self.assertRaises(ValueError):
                summarize_accesses(profile, max_sites=0)
            good = path.read_bytes()
            path.write_bytes(good[:-1])
            with self.assertRaises(FormatError):
                Profile(path)
            path.write_bytes(good[:8] + struct.pack("<I", 99) + good[12:])
            with self.assertRaises(FormatError):
                Profile(path)
            path.write_bytes(header.pack(b"REPROF01", 1, 64, 64, 0, 1024, 0, 0, 0, (1 << 64) - 1) + rows[0])
            with self.assertRaises(FormatError):
                Profile(path)
            self.assertEqual(len(list(Profile(path, allow_incomplete=True))), 1)
            site = record.pack(1, 9, 4, 0x107c68, 0, 1, 1, 0x1000, 10, 0x6000, 3)
            example = record.pack(8, 9, 4, 0x107c68, 0, 1, 2, 0x1000, 3, 0, 0)
            other = record.pack(8, 9, 4, 0x107c68, 1, 1, 3, 0, 7, 0, 0)
            path.write_bytes(header.pack(b"REPROF02", 2, 64, 64, 1, 1024, 3, 0, 0, (1 << 64) - 1) + site + example + other)
            summary = summarize_accesses(Profile(path))
            self.assertEqual(summary["sites"][0].count, 10)
            self.assertEqual(summary["sites"][0].maximum, 0x6000)
            self.assertEqual(summary["sites"][0].repeated_previous, 3)
            self.assertEqual(summary["sites"][0].examples[0x1000], 3)
            self.assertEqual(summary["sites"][0].other_addresses, 7)

        # Version3 timestamps are appended, not sampled timing aggregates.
        from reemotion_profiling import timestamp_points, segment_intervals
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "trace.reprof"
            env = dict(FIXTURES.env, REEMOTION_TEST_PROFILE_EXPORT=str(path))
            subprocess.run([str(FIXTURES.host_application_tests), "--no-colors",
                            "--test-case=Binary segment points*,Binary LZ4 stream*,Binary GS records*"],
                           env=env, check=True, timeout=30)
            if path.exists():  # Timestamp collection is compiled out in OFF.
                profile = Profile(path)
                self.assertEqual(profile.header.version, 4)
                points = list(timestamp_points(profile))
                self.assertEqual(len(points), 5)
                pairs = list(segment_intervals(profile))
                self.assertEqual(len(pairs), 2)
                self.assertEqual(pairs[0][0].identity, 0xffffffff10002010)
                self.assertEqual(pairs[1][0].site, 3)
                self.assertEqual(pairs[1][1].value2, 200)
                self.assertTrue(all(a.value0 <= b.value0 and a.value1 <= b.value1 for a, b in pairs))
            gs_path = Path(str(path) + ".gs")
            if gs_path.exists():
                from reemotion_profiling import gs_records, gs_cpu_summary
                gp = Profile(gs_path)
                rows = list(gs_records(gp))
                self.assertEqual(len(rows), 4)
                self.assertEqual([r.width for r in rows], [0, 0, 1, 2])
                self.assertEqual(rows[2].value2, 20)
                totals = gs_cpu_summary(gp)
                self.assertEqual(totals['geometry']['cpu_ns'], 15)
                self.assertEqual(totals['cache']['cpu_ns'], 5)
                self.assertEqual(totals['geometry']['wall_ns'], 100)
            linked = Profile(str(path) + ".stream")
            rows = list(linked)
            self.assertEqual(len(rows), 4092)
            self.assertEqual(rows[:1023], rows[1023:2046])
            self.assertEqual(rows[:1023], rows[3069:])
            self.assertLess((Path(str(path) + ".stream")).stat().st_size, 64 + 4092 * 64)
            # Exercise strict bounds and broken/truncated streams using one raw block.
            def v3(body, count=1, flags=1, records=1):
                return header.pack(b"REPROF03", 3, 64, 64, flags, 4096, records, 0, 0, (1 << 64) - 1) + body
            point0 = record.pack(9, 32, 0, 0x1263c0, 0, 1, 1, 7, 100, 40, 0)
            point1 = record.pack(9, 32, 0, 0x1263c0, 1, 1, 1, 7, 200, 60, 10)
            raw = point0 + point1
            good = v3(struct.pack("<IIII", len(raw), len(raw), 2, 0) + raw, records=2)
            path.write_bytes(good)
            self.assertEqual(len(list(segment_intervals(Profile(path)))), 1)
            path.write_bytes(good[:-1])
            with self.assertRaises(FormatError):
                Profile(path)
            path.write_bytes(v3(struct.pack("<IIII", 1, 64, 1, 1) + b"\xff"))
            with self.assertRaises(FormatError):
                list(Profile(path))
            path.write_bytes(v3(struct.pack("<IIII", 1, 64 * 1025, 1025, 1) + b"x"))
            with self.assertRaises(FormatError):
                Profile(path)
            path.write_bytes(v3(struct.pack("<IIII", 64, 64, 1, 0) + point0))
            with self.assertRaises(FormatError):
                list(segment_intervals(Profile(path)))
            path.write_bytes(v3(struct.pack("<IIII", 64, 64, 1, 0) + point1))
            with self.assertRaises(FormatError):
                list(segment_intervals(Profile(path)))
            # Reversed CPU timestamps cannot silently become negative durations.
            invalid = record.pack(9, 32, 0, 0x1263c0, 1, 1, 1, 7, 200, 39, 10)
            path.write_bytes(v3(struct.pack("<IIII", 128, 128, 2, 0) + point0 + invalid, records=2))
            with self.assertRaises(FormatError):
                list(segment_intervals(Profile(path)))

    def test_window_invalid_video_driver(self):
        env = dict(FIXTURES.env, SDL_VIDEODRIVER="dummy")
        # Package windows require a Vulkan surface. The dummy video driver's
        # serial lifecycle is covered by the library test with graphics off.
        env["SDL_VIDEODRIVER"] = "reemotion-missing-driver"
        result = subprocess.run([str(FIXTURES.run_tool), "--window"],
                                env=env, capture_output=True, timeout=20)
        self.assertEqual(result.returncode, 1)
        self.assertEqual(result.stdout, b"")
        self.assertIn(b"Cannot initialize SDL video", result.stderr)
        result = subprocess.run([str(FIXTURES.run_tool), "--window", "--window"],
                                env=env, capture_output=True, timeout=20)
        self.assertEqual(result.returncode, 2)
        self.assertEqual(result.stdout, b"")


class SerialRuntimeCliTests(unittest.TestCase):
    def test_startup_storage_directory(self):
        package = FIXTURES.elf.parent / "serial.host.elf"
        with tempfile.TemporaryDirectory(prefix="launch storage ") as directory:
            root = Path(directory) / "persistent data"
            result = subprocess.run([str(FIXTURES.run_tool), str(package),
                                     "--data-dir", str(root), "--engine", "auto", "--iop", "disabled"],
                                    capture_output=True, env=FIXTURES.env, timeout=20)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stdout, b"Hello ReEmotion!\r\n")
            self.assertEqual(result.stderr, b"")
            self.assertFalse(root.exists())
            nvram = Path(directory) / "console.nvm"
            card = Path(directory) / "existing card.ps2"
            nvram.write_bytes(b"nvram sentinel")
            card.write_bytes(b"card sentinel")
            result = subprocess.run([str(FIXTURES.run_tool), str(package),
                                     "--data-dir", directory, "--iop", "disabled"],
                                    capture_output=True, env=FIXTURES.env, timeout=20)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stdout, b"Hello ReEmotion!\r\n")
            self.assertFalse(root.exists())
            self.assertEqual(nvram.read_bytes(), b"nvram sentinel")
            self.assertEqual(card.read_bytes(), b"card sentinel")
            blocked = Path(directory) / "file"
            blocked.write_text("existing data")
            for args, code in ((["--data-dir"], 2),
                               (["--data-dir", ""], 2),
                               (["--data-dir", str(root), "--data-dir", str(root)], 2),
                               (["--data-dir", str(blocked)], 1)):
                result = subprocess.run([str(FIXTURES.run_tool), str(package), *args],
                                        capture_output=True, env=FIXTURES.env, timeout=20)
                self.assertEqual(result.returncode, code)
                self.assertEqual(result.stdout, b"")
                self.assertTrue(result.stderr)
            self.assertEqual(blocked.read_text(), "existing data")

    def test_serial_execution_cli(self):
        package = FIXTURES.elf.parent / "serial.host.elf"
        result = subprocess.run([str(FIXTURES.run_tool), str(package)],
                                capture_output=True, env=FIXTURES.env, timeout=20)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout, b"Hello ReEmotion!\r\n")
        self.assertEqual(result.stderr, b"")
        with tempfile.TemporaryDirectory(prefix="native serial ") as directory:
            copied = Path(directory) / "serial package.elf"
            shutil.copyfile(package, copied)
            result = subprocess.run([str(FIXTURES.run_tool), str(copied)],
                                    capture_output=True, env=FIXTURES.env, timeout=20)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stdout, b"Hello ReEmotion!\r\n")

    def test_interpreter_execution_cli(self):
        package = FIXTURES.elf.parent / "serial.host.elf"
        for mode in ("auto", "interpreter"):
            result = subprocess.run([str(FIXTURES.run_tool), str(package), "--engine", mode],
                                    capture_output=True, env=FIXTURES.env, timeout=20)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stdout, b"Hello ReEmotion!\r\n")
            self.assertEqual(result.stderr, b"")

    def test_cli_failures(self):
        for args, code in (([], 2), (["--unknown"], 2), (["missing-package.elf"], 1),
                           (["missing-package.elf", "--engine", "unknown"], 2),
                           (["missing-package.elf", "--engine", "native"], 2),
                           (["missing-package.elf", "--engine"], 2),
                           (["missing-package.elf", "--engine", "auto", "--engine", "interpreter"], 2),
                           (["missing-package.elf", "--iop"], 2),
                           (["missing-package.elf", "--iop", "unknown"], 2),
                           (["missing-package.elf", "--iop", "enabled", "--iop", "disabled"], 2)):
            result = subprocess.run([str(FIXTURES.run_tool), *args], capture_output=True, timeout=20)
            self.assertEqual(result.returncode, code)
            self.assertEqual(result.stdout, b"")
            self.assertTrue(result.stderr)
        with tempfile.TemporaryDirectory() as directory:
            corrupt = Path(directory) / "bad.elf"
            corrupt.write_bytes(b"invalid")
            result = subprocess.run([str(FIXTURES.run_tool), str(corrupt)], capture_output=True, timeout=20)
            self.assertEqual(result.returncode, 1)
            self.assertEqual(result.stdout, b"")
            self.assertTrue(result.stderr)


class ArithmeticHomebrewTests(unittest.TestCase):
    def test_vu0_microprogram_is_owned_data_not_ee_code(self):
        elf = FIXTURES.vu0_elf
        result = subprocess.run([str(FIXTURES.elf_info), str(elf)], capture_output=True,
                                text=True, check=True, timeout=20)
        metadata = json.loads(result.stdout)
        symbols = subprocess.run(["mips64r5900el-ps2-elf-readelf", "--symbols", "--wide", str(elf)],
                                 capture_output=True, text=True, check=True, timeout=20).stdout
        addresses = {}
        for line in symbols.splitlines():
            fields = line.split()
            if len(fields) == 8 and fields[-1] in ("vu0_smoke_code_start", "vu0_smoke_code_end"):
                addresses[fields[-1]] = int(fields[1], 16)
        self.assertEqual(set(addresses), {"vu0_smoke_code_start", "vu0_smoke_code_end"})
        start, end = addresses["vu0_smoke_code_start"], addresses["vu0_smoke_code_end"]
        blob = (elf.parent / "vector_add.bin").read_bytes()
        self.assertEqual(end-start, len(blob))
        self.assertEqual(start % 16, 0)
        # Independent instruction-pair encoding for the small assembler fixture.
        nop = (0x8000033c, 0x000002ff)
        pairs = [(0x01e10000, 0x000002ff), (0x01e20001, 0x000002ff),
                 nop, nop, nop, (0x8000033c, 0x01e208e8), nop, nop, nop,
                 (0x03e01802, 0x000002ff), (0x8000033c, 0x400002ff), nop]
        self.assertEqual(blob, b"".join(struct.pack("<II", *pair) for pair in pairs))
        owned = [segment for segment in metadata["program_headers"] if segment["type"] == 1
                 and segment["virtual_address"] <= start
                 and end <= segment["virtual_address"] + segment["file_size"]]
        self.assertEqual(len(owned), 1)
        offset = owned[0]["offset"] + start - owned[0]["virtual_address"]
        self.assertEqual(elf.read_bytes()[offset:offset+len(blob)], blob)
        for candidate in metadata["code_candidates"]:
            self.assertTrue(end <= candidate["guest_address"] or
                            start >= candidate["guest_address"] + candidate["size"])
        disasm = subprocess.run([str(FIXTURES.disasm), str(elf)], capture_output=True,
                                text=True, timeout=20)
        self.assertEqual(disasm.returncode, 0)
        self.assertIn("ctc2", disasm.stdout)
        self.assertIn("cfc2", disasm.stdout)
        self.assertIn("vcallms 0x00000000", disasm.stdout)
        self.assertEqual(disasm.stderr, "")
        # Discovery covers the complete suite with a fixed instruction budget;
        # use the full VU workflow timeout for serial analysis.
        lifted = subprocess.run([str(FIXTURES.ir_tool), str(elf), "--no-data", "--discover-vu"], capture_output=True,
                                text=True, timeout=120)
        self.assertEqual(lifted.returncode, 0, lifted.stderr)
        self.assertIn("ee.vcallms uimm15(0)", lifted.stdout)
        self.assertIn("vu0.program 0", lifted.stdout)
        self.assertIn("bytes=96", lifted.stdout)
        self.assertIn(f"crc32c=0x{crc32c(blob):08x}", lifted.stdout)
        self.assertIn("resolved=true", lifted.stdout)

class VuPrecompileTests(unittest.TestCase):
    def test_discovery_and_precompile_from_standalone_ir(self):
        directory = FIXTURES.vu0_elf.parent
        module = directory / "vu0.ps2ir"
        subprocess.run([str(FIXTURES.ir_tool), str(FIXTURES.vu0_elf), "--no-data", "--discover-vu",
                        "--output", str(directory / "vu0.ir"), "--emit-binary", str(module)], check=True, timeout=120)
        inspection = subprocess.run([str(FIXTURES.ir_tool), "--load-ir", str(module), "--no-data", "--discover-vu"],
                                    capture_output=True, text=True, check=True, timeout=120)
        self.assertEqual(inspection.stdout,(directory / "vu0.ir").read_text())
        # Object emission is owned by VuExecutionTests; reuse the prepared object.
        obj = directory / "vu0.O3.o"
        with tempfile.TemporaryDirectory(prefix="vu precompile ") as temp:
            copy = Path(temp) / "vu module.ps2ir"
            shutil.copyfile(module,copy)
            result = subprocess.run(fixture_compiler_command([str(FIXTURES.lower_tool),str(copy),"--vu-only","--opt","O3"]),
                                    capture_output=True,timeout=120)
            self.assertEqual(result.returncode,0,result.stderr)
            self.assertIn(b"reemotion_vu0_m1_b0_v7",result.stdout)
            result = subprocess.run(fixture_compiler_command([str(FIXTURES.lower_tool),str(copy),"--vu-only","--output",str(copy)]),
                                    capture_output=True,timeout=120)
            self.assertEqual(result.returncode,1)
            self.assertEqual(copy.read_bytes(),module.read_bytes())
        # Kernels have no native application ABI marker and cannot masquerade as
        # a complete EE package accepted by the product linker/loader.
        result = subprocess.run([str(FIXTURES.link_tool),str(obj),"--output",str(directory / "not-a-package.elf")],
                                capture_output=True,timeout=120)
        self.assertEqual(result.returncode,1)

class EeOverlayTests(unittest.TestCase):
    def test_standalone_collection_and_current_byte_execution(self):
        directory = FIXTURES.ee_elf.parent
        symbols = subprocess.run(["mips64r5900el-ps2-elf-readelf", "--symbols", "--wide", str(FIXTURES.ee_elf)],
                                 check=True, capture_output=True, text=True, timeout=20).stdout
        entry = next(int(fields[1], 16) for line in symbols.splitlines()
                     if len(fields := line.split()) == 8 and fields[-1] == "serial_overlay_entry")
        startup = directory / "overlay-startup.elf"
        data = bytearray(FIXTURES.ee_elf.read_bytes())
        struct.pack_into("<I", data, 24, entry)
        startup.write_bytes(data)
        collection = directory / "overlay.ps2ir"
        text = directory / "overlay.ir"
        arguments = [str(FIXTURES.ir_tool), str(startup)]
        uploads = []
        for version in (1, 2):
            upload = directory / f"overlay-input-v{version}.bin"
            shutil.copyfile(directory / f"overlay-v{version}.bin", upload)
            uploads.append(upload)
            arguments += ["--overlay", str(upload),
                          "--overlay-base", "0x80000", "--overlay-entry", "0x80000"]
        subprocess.run([*arguments, "--emit-binary", str(collection), "--output", str(text), "--no-data"],
                       check=True, env=FIXTURES.env, timeout=30)
        self.assertIn('role=overlay', text.read_text())
        self.assertIn('entry=0x00080000', text.read_text())
        # Offline modules remain independently owned; the compiler consumes the
        # collection after the input ELF and raw upload files have been hidden.
        inspection = subprocess.run([str(FIXTURES.ir_tool), "--load-ir", str(collection), "--format", "json"],
                                    check=True, capture_output=True, text=True, env=FIXTURES.env, timeout=30)
        metadata = json.loads(inspection.stdout)
        self.assertEqual(len(metadata["images"]), 3)
        self.assertEqual([image["module"]["entry_pc"] for image in metadata["images"]][1:],
                         [0x80000, 0x80000])
        before = collection.read_bytes()
        alias = subprocess.run([str(FIXTURES.ir_tool), "--load-ir", str(collection),
                                "--emit-binary", str(collection)],
                               capture_output=True, env=FIXTURES.env, timeout=20)
        self.assertEqual(alias.returncode, 1)
        self.assertEqual(collection.read_bytes(), before)
        startup.unlink()
        for upload in uploads:
            upload.unlink()
        with tempfile.TemporaryDirectory(prefix="EE overlay package ") as temporary:
            root = Path(temporary)
            standalone = root / "standalone collection.ps2ir"
            shutil.copyfile(collection, standalone)
            objects = root / "ordered objects"
            subprocess.run(fixture_compiler_command([str(FIXTURES.lower_tool), str(standalone), "--opt", "O3", "--threads", "1",
                            "--emit", "objects", "--output", str(objects)]), check=True, env=FIXTURES.env, timeout=120)
            package = directory / "overlay.host.elf"
            subprocess.run([str(FIXTURES.link_tool), str(objects), "--output", str(package)],
                           check=True, env=FIXTURES.env, timeout=60)
            inspected = subprocess.run([str(FIXTURES.llvm_readelf), "--sections", str(package)],
                                       check=True, capture_output=True, text=True, timeout=20).stdout
            self.assertIn(".reemotion.ee.directory", inspected)
            self.assertNotIn(".reemotion.ir", inspected)
            expected = (FIXTURES.root / "tests/homebrew/homebrew-ee/overlay-expected.txt").read_bytes().replace(b"\n", b"\r\n")
            for engine in ("auto", "interpreter"):
                output = subprocess.run([str(FIXTURES.run_tool), str(package), "--engine", engine],
                                        capture_output=True, env=FIXTURES.env, timeout=20)
                self.assertEqual(output.returncode, 0, output.stderr)
                self.assertEqual(output.stdout, expected)
                self.assertEqual(output.stderr, b"")
                (directory / f"overlay.{engine}.serial.txt").write_bytes(output.stdout)
            # Runtime captures belong to the selected package directory,
            # including spaces, independently of the process working directory.
            game = root / "captured game"
            game.mkdir()
            capture_package = game / "game.host.elf"
            shutil.copyfile(package, capture_package)
            self.assertFalse((game / "ee").exists())
            captured = subprocess.run([str(FIXTURES.run_tool), str(capture_package),
                                      "--iop", "disabled"],
                                     capture_output=True, env=FIXTURES.env, timeout=30)
            self.assertEqual(captured.returncode, 0, captured.stderr)
            self.assertEqual(captured.stdout, expected)
            captures = list((game / "ee").glob("*.ee"))
            self.assertEqual(len(captures), 1)
            capture = captures[0]
            raw_capture = capture.read_bytes()
            self.assertEqual(raw_capture[:8], b"REEFILE1")
            self.assertEqual(struct.unpack_from("<I", raw_capture, 44)[0], 2)
            self.assertEqual(capture.name, f"{struct.unpack_from('<Q', raw_capture, 32)[0]:016x}{struct.unpack_from('<Q', raw_capture, 24)[0]:016x}.ee")
            self.assertTrue(all(path.is_file() for path in (game / "ee").iterdir()))
            self.assertEqual(captured.stderr, b"")
            capture_startup = root / "capture startup.elf"
            capture_startup.write_bytes(data)
            captured_collection = root / "captured collection.ps2ir"
            captured_text = root / "captured.ir"
            importing = [str(FIXTURES.ir_tool), str(capture_startup),
                         "--code-capture", str(capture)]
            for version in (1, 2):
                importing += ["--overlay", str(directory / f"overlay-v{version}.bin"),
                              "--overlay-base", "0x80000", "--overlay-entry", "0x80000"]
            subprocess.run([*importing, "--emit-binary", str(captured_collection),
                            "--output", str(captured_text), "--no-data"],
                           check=True, env=FIXTURES.env, timeout=30)
            imported = subprocess.run([str(FIXTURES.ir_tool), "--load-ir", str(captured_collection),
                                       "--format", "json"], check=True, capture_output=True,
                                      env=FIXTURES.env, timeout=30)
            self.assertEqual(len(json.loads(imported.stdout)["images"]), 4)
            collision = subprocess.run([*importing, "--emit-binary", str(capture)],
                                       capture_output=True, env=FIXTURES.env, timeout=30)
            self.assertEqual(collision.returncode, 1)
            self.assertEqual(capture.read_bytes(), raw_capture)
            broken = root / "bad capture.eec"
            corrupt = bytearray(raw_capture)
            corrupt[48] ^= 1
            broken.write_bytes(corrupt)
            rejected = subprocess.run([str(FIXTURES.ir_tool), str(capture_startup),
                                       "--code-capture", str(broken)], capture_output=True,
                                      env=FIXTURES.env, timeout=30)
            self.assertEqual(rejected.returncode, 1)
            rebuilt = root / "captured objects"
            subprocess.run(fixture_compiler_command([str(FIXTURES.lower_tool), str(captured_collection),
                            "--opt", "O3", "--threads", "1", "--emit", "objects", "--output", str(rebuilt)]),
                           check=True, env=FIXTURES.env, timeout=120)
            rebuilt_package = root / "captured.host.elf"
            subprocess.run([str(FIXTURES.link_tool), str(rebuilt), "--output", str(rebuilt_package)],
                           check=True, env=FIXTURES.env, timeout=30)
            for engine in ("auto", "interpreter"):
                result = subprocess.run([str(FIXTURES.run_tool), str(rebuilt_package),
                                         "--engine", engine, "--iop", "disabled"],
                                        capture_output=True, env=FIXTURES.env, timeout=30)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertEqual(result.stdout, expected)
                self.assertEqual(result.stderr, b"")
            # Default output-driven import needs neither a capture flag nor
            # manually attached snapshots. Repeated observations deduplicate.
            repeated = subprocess.run([str(FIXTURES.run_tool), str(capture_package), "--iop", "disabled"],
                                      capture_output=True, env=FIXTURES.env, timeout=30)
            self.assertEqual(repeated.returncode, 0, repeated.stderr)
            self.assertEqual(list((game / "ee").glob("*.ee")), [capture])
            self.assertEqual(capture.read_bytes(), raw_capture)
            automatic_objects = game / "aot-objects"
            automatic = subprocess.run(fixture_compiler_command([str(FIXTURES.lower_tool), str(standalone),
                            "--opt", "O3", "--threads", "1", "--emit", "objects", "--output", str(automatic_objects)]),
                           capture_output=True, env=FIXTURES.env, timeout=120)
            self.assertEqual(automatic.returncode, 0, automatic.stderr)
            self.assertIn(b"1 code versions", automatic.stderr)
            # A new observation arriving after compilation must survive linking.
            # A new address for the compiled content is already supported.
            size = struct.unpack_from("<I", raw_capture, 40)[0]
            origin_at = 48 + size
            extra = bytearray(raw_capture[origin_at:origin_at + 64])
            struct.pack_into("<I", extra, 40, 0xb0000)
            struct.pack_into("<I", extra, 52, 0xb0000)
            expanded = bytearray(raw_capture + extra)
            struct.pack_into("<Q", expanded, 16, len(expanded))
            struct.pack_into("<I", expanded, 44, 3)
            capture.write_bytes(expanded)
            # Different content at an uncompiled address must remain. Obtain
            # its real memory hash from the earlier interpreter capture.
            known = next(path for path in (directory / "ee").glob("*.ee")
                         if (blob := path.read_bytes())[:8] == b"REEFILE1"
                         and struct.unpack_from("<I", blob, 40)[0] == 12
                         and blob[48:60] == (directory / "overlay-v1.bin").read_bytes())
            pending = game / "ee" / known.name
            pending_data = bytearray(raw_capture[:48] + known.read_bytes()[48:60] + raw_capture[origin_at:origin_at + 64])
            pending_data[24:40] = known.read_bytes()[24:40]
            struct.pack_into("<Q", pending_data, 16, len(pending_data))
            struct.pack_into("<I", pending_data, 44, 1)
            struct.pack_into("<I", pending_data, origin_at + 40, 0xa0000)
            struct.pack_into("<I", pending_data, origin_at + 52, 0xa0000)
            pending.write_bytes(pending_data)
            failed_link = subprocess.run([str(FIXTURES.link_tool), str(automatic_objects),
                                          "--output", str(game / "missing" / "bad.host.elf")],
                                         capture_output=True, env=FIXTURES.env, timeout=30)
            self.assertEqual(failed_link.returncode, 1)
            self.assertTrue(capture.exists())
            automatic_package = game / "automatic.host.elf"
            linked = subprocess.run([str(FIXTURES.link_tool), str(automatic_objects),
                                     "--output", str(automatic_package)], capture_output=True,
                                    env=FIXTURES.env, timeout=30)
            self.assertEqual(linked.returncode, 0, linked.stderr)
            self.assertFalse(capture.exists())
            self.assertTrue(pending.exists())
            before_capture = set((game / "ee").glob("*.ee"))
            run = subprocess.run([str(FIXTURES.run_tool), str(automatic_package), "--iop", "disabled"],
                                 capture_output=True, env=FIXTURES.env, timeout=30)
            self.assertEqual(run.returncode, 0, run.stderr)
            self.assertEqual(run.stdout, expected)
            after_capture = set((game / "ee").glob("*.ee")) - before_capture
            self.assertFalse(after_capture)  # Both relocated calls execute AOT.
            invalid = root / "invalid collection.ps2ir"
            invalid.write_bytes(collection.read_bytes()[:-1])
            failed = subprocess.run(fixture_compiler_command([str(FIXTURES.lower_tool), str(invalid), "--emit", "obj", "--threads", "1", "--output", str(root / "partial.o")]),
                                    capture_output=True, env=FIXTURES.env, timeout=20)
            self.assertEqual(failed.returncode, 1)
            self.assertFalse((root / "partial.o").exists())
            self.assertEqual(failed.stdout, b"")
            self.assertTrue(failed.stderr)
            # The same multi-image input also generates AArch64 objects;
            # product container linking/execution remains x86_64 here.
            arm = root / "aarch64 objects"
            subprocess.run(fixture_compiler_command([str(FIXTURES.lower_tool), str(captured_collection), "--target", "aarch64",
                            "--opt", "O3", "--threads", "1", "--emit", "objects", "--output", str(arm)]),
                           check=True, env=FIXTURES.env, timeout=120)
            for obj in arm.glob("*.o"):
                header = subprocess.run([str(FIXTURES.llvm_readelf), "--file-header", str(obj)],
                                        check=True, capture_output=True, text=True, timeout=20).stdout
                self.assertIn("AArch64", header)
        for extra in (("--overlay-base", "0x80000"), ("--overlay-entry", "bad"),
                      ("--overlay", str(directory / "overlay-v1.bin"), "--overlay-base", "0x80000", "--overlay-base", "0x80000")):
            failed = subprocess.run([str(FIXTURES.ir_tool), str(startup), *extra],
                                    capture_output=True, env=FIXTURES.env, timeout=20)
            self.assertEqual(failed.returncode, 2)
            self.assertEqual(failed.stdout, b"")


class EeMmiExecutionTests(unittest.TestCase):
    def test_ee_mmi_native_first_and_dual_target_output(self):
        directory = FIXTURES.ee_elf.parent
        source = FIXTURES.root / "tests/homebrew/homebrew-ee"
        module = directory / "ee.ps2ir"
        subprocess.run([str(FIXTURES.ir_tool), str(FIXTURES.ee_elf), "--output", str(directory / "ee.ir"),
                        "--emit-binary", str(module)], check=True, env=FIXTURES.env, timeout=30)
        inspection = (directory / "ee.ir").read_text()
        for opcode in "add sub dadd daddi dsub bltzal bltzl bgezl bltzall bgezall blezl bgtzl bc0fl bc0tl tge tgeu tlt tltu tne tgei tgeiu tlti tltiu teqi tnei".split():
            self.assertRegex(inspection, rf"\bee\.{opcode}\s")
        # Compare independently written instruction words to what PS2DEV actually
        # assembled; no production decoder generates the expected words.
        object_path = Path((directory / "probes-object.txt").read_text().strip())
        symbols = subprocess.run(["mips64r5900el-ps2-elf-readelf", "--symbols", "--wide", str(object_path)],
                                 check=True, capture_output=True, text=True, timeout=20).stdout
        positions = {fields[-1][len("mmi_probe_"):]: int(fields[1], 16)
                     for line in symbols.splitlines()
                     if len(fields := line.split()) == 8 and fields[-1].startswith("mmi_probe_")}
        raw = directory / "probes.bin"
        subprocess.run(["mips64r5900el-ps2-elf-objcopy", "-O", "binary", "--only-section=.text", str(object_path), str(raw)],
                       check=True, timeout=20)
        data = raw.read_bytes()
        vectors = re.findall(r"^MMI_CASE\((\w+), (0x[0-9a-f]+),", (source / "mmi_cases.def").read_text(), re.MULTILINE)
        self.assertEqual(set(positions), {name for name, _ in vectors})
        for name, encoding in vectors:
            self.assertEqual(struct.unpack_from("<I", data, positions[name])[0], int(encoding, 16), name)
        for target in ("x86_64", "aarch64"):
            objects = directory / f"ee.{target}.O3.objects"
            subprocess.run(fixture_compiler_command([str(FIXTURES.lower_tool), str(module), "--target", target, "--opt", "O3",
                            "--emit", "objects", "--threads", "1", "--output", str(objects)]), check=True, env=FIXTURES.env, timeout=120)
            final_ir = directory / f"ee.{target}.O3.llvm"
            subprocess.run(fixture_compiler_command([str(FIXTURES.lower_tool), str(module), "--target", target, "--opt", "O3",
                            "--emit", "thinlto-llvm", "--output", str(final_ir)]), check=True, env=FIXTURES.env, timeout=120)
            units = list(final_ir.glob("*.ll"))
            self.assertTrue(units)
            for unit in units:
                subprocess.run([str(FIXTURES.llvm_opt), "-passes=verify", "-disable-output", str(unit)], check=True, timeout=30)
            for obj in objects.glob("*.o"):
                inspected = subprocess.run([str(FIXTURES.llvm_readelf), "--file-header", str(obj)],
                                           check=True, capture_output=True, text=True, timeout=20).stdout
                self.assertIn("AArch64" if target == "aarch64" else "X86-64", inspected)
            if target == "x86_64":
                package = directory / "ee.host.elf"
                subprocess.run([str(FIXTURES.link_tool), str(objects), "--output", str(package)], check=True, env=FIXTURES.env, timeout=30)
        expected = (source / "expected.txt").read_bytes().replace(b"\n", b"\r\n")
        for engine in ("auto", "interpreter"):
            result = subprocess.run([str(FIXTURES.run_tool), str(directory / "ee.host.elf"), "--engine", engine, "--iop", "disabled"],
                                    capture_output=True, env=FIXTURES.env, timeout=60)
            (directory / f"ee.{engine}.serial.txt").write_bytes(result.stdout)
            self.assertEqual(result.returncode, 0, result.stderr.decode() + result.stdout.decode())
            self.assertEqual(result.stderr, b"")
            self.assertEqual(result.stdout, expected)


class ArithmeticExecutionTests(unittest.TestCase):
    def test_cop1_serial_results_in_all_profiles_and_engines(self):
        expected = (FIXTURES.root / "tests/homebrew/hello-reemotion-cop1/expected.txt").read_bytes()
        expected = expected.replace(b"\n", b"\r\n")
        directory = FIXTURES.cop1_elf.parent
        for profile in ("compatible", "fast", "accurate"):
            obj, package = directory / f"cop1.{profile}.o", directory / f"cop1.{profile}.host.elf"
            subprocess.run(fixture_compiler_command([str(FIXTURES.lower_tool), str(FIXTURES.cop1_ir), "--fp-profile", profile,
                            "--opt", "O3", "--emit", "obj", "--threads", "1", "--output", str(obj)]), check=True, timeout=60)
            subprocess.run([str(FIXTURES.link_tool), str(obj), "--output", str(package)], check=True, timeout=20)
            for engine in ("auto", "interpreter"):
                result = subprocess.run([str(FIXTURES.run_tool), str(package), "--cop1", "enabled",
                                         "--engine", engine], capture_output=True, timeout=20)
                (directory / f"cop1.{profile}.{engine}.serial.txt").write_bytes(result.stdout)
                self.assertEqual(result.returncode, 0, result.stdout.decode("ascii") + str(result.stderr))
                self.assertEqual(result.stderr, b"")
                self.assertEqual(result.stdout, expected)
            for args, code in (([], 1), (["--cop1", "disabled"], 1), (["--cop1", "unknown"], 2),
                               (["--cop1", "enabled", "--cop1", "enabled"], 2)):
                result = subprocess.run([str(FIXTURES.run_tool), str(package), *args],
                                        capture_output=True, timeout=20)
                self.assertEqual(result.returncode, code)
                self.assertEqual(result.stdout, b"")
                self.assertTrue(result.stderr)


class VuFullExecutionTests(unittest.TestCase):
    def test_static_tlb_package_execution(self):
        directory = FIXTURES.tlb_elf.parent
        expected = (FIXTURES.root / "tests/homebrew/hello-reemotion-tlb/expected.txt").read_bytes().replace(b"\n", b"\r\n")
        mode = "O3"
        ll = directory / f"tlb.{mode}.ll"
        obj = directory / f"tlb.{mode}.o"
        package = directory / f"tlb.{mode}.host.elf"
        subprocess.run(fixture_compiler_command([str(FIXTURES.lower_tool), str(directory / "tlb.ps2ir"), "--opt", mode, "--output", str(ll)]), check=True, timeout=60)
        subprocess.run([str(FIXTURES.llvm_opt), "-passes=verify", "-disable-output", str(ll)], check=True, timeout=30)
        subprocess.run(fixture_compiler_command([str(FIXTURES.lower_tool), str(directory / "tlb.ps2ir"), "--opt", mode, "--emit", "obj", "--threads", "1", "--output", str(obj)]), check=True, timeout=60)
        subprocess.run([str(FIXTURES.link_tool), str(obj), "--output", str(package)], check=True, timeout=30)
        # Repeated IRX options add definitions to the same product object.
        result = subprocess.run(fixture_compiler_command([str(FIXTURES.lower_tool), str(FIXTURES.ps2ir),
                                 "--iop-irx", str(FIXTURES.iop_irx),
                                 "--iop-irx", str(FIXTURES.iop_irx), "--emit", "obj", "--threads", "1",
                                 "--opt", "O3", "--output", str(directory / "multiple.o")]),
                                capture_output=True, timeout=60)
        self.assertEqual(result.returncode, 0, result.stderr)
        subprocess.run([str(FIXTURES.link_tool), str(directory / "multiple.o"),
                        "--output", str(directory / "multiple.host.elf")], check=True, timeout=30)
        for engine in ("auto", "interpreter"):
            result = subprocess.run([str(FIXTURES.run_tool), str(package), "--engine", engine], capture_output=True, timeout=30)
            (directory / f"tlb.{mode}.{engine}.serial.txt").write_bytes(result.stdout)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stdout, expected)
            self.assertEqual(result.stderr, b"")

    def test_complete_ee_upload_execution_and_serial_output(self):
        for fixture in FIXTURES.vu_full_fixtures:
            directory = fixture.parent
            expected = (FIXTURES.root / "tests/homebrew" / directory.name / "expected.txt").read_bytes().replace(b"\n",b"\r\n")
            package = directory / "ee-vu.host.elf"
            for engine in ("auto", "interpreter"):
                with self.subTest(fixture=directory.name,engine=engine):
                    result = subprocess.run([str(FIXTURES.run_tool),str(package),"--cop2","enabled","--engine",engine],
                                            capture_output=True,timeout=30)
                    (directory / f"ee-vu.{engine}.serial.txt").write_bytes(result.stdout)
                    self.assertEqual(result.returncode,0,result.stdout.decode()+str(result.stderr))
                    self.assertEqual(result.stderr,b"")
                    self.assertEqual(result.stdout,expected)
            for args, code in (([],1),(["--cop2","disabled"],1),(["--cop2","unknown"],2),
                    (["--cop2","enabled","--cop2","enabled"],2)):
                result = subprocess.run([str(FIXTURES.run_tool),str(package),*args],capture_output=True,timeout=30)
                self.assertEqual(result.returncode,code)
                self.assertEqual(result.stdout,b"")
                self.assertTrue(result.stderr)

    def test_complete_module_object_output(self):
        for fixture in FIXTURES.vu_full_fixtures:
            directory = fixture.parent
            mode = "O3"
            module = directory / "ee-vu.ps2ir"
            ll = directory / f"ee-vu.{mode}.ll"
            subprocess.run(fixture_compiler_command([str(FIXTURES.lower_tool),str(module),"--include-vu","--opt",mode,"--output",str(ll)]),check=True,timeout=120)
            subprocess.run([str(FIXTURES.llvm_opt),"-passes=verify","-disable-output",str(ll)],check=True,timeout=30)
            obj = directory / f"ee-vu.{mode}.o"
            symbols = subprocess.run([str(FIXTURES.llvm_readelf),"--symbols","--wide",str(obj)],capture_output=True,text=True,check=True,timeout=30).stdout
            self.assertIn("reemotion_lowered_m1",symbols)
            self.assertIn("reemotion_vu0_m1_b0_v7",symbols)
            self.assertNotRegex(symbols,r"UND\s+(memcpy|memmove|memset)\b")
            (directory / "ee-vu.O3.asm").write_bytes(subprocess.run([str(FIXTURES.llvm_objdump),"--disassemble",str(directory / "ee-vu.O3.o")],capture_output=True,check=True,timeout=30).stdout)



def prepare_gs_fixture():
    directory = build_fixture(build_environment(FIXTURES.build, FIXTURES.jobs), "homebrew-gs")
    destination = directory / "groups"
    destination.mkdir(parents=True, exist_ok=True)
    elf = directory / "homebrew-gs-groups.elf"
    module, obj, package = (destination / name for name in ("gs.ps2ir", "gs.O3.o", "gs.host.elf"))
    subprocess.run([str(FIXTURES.ir_tool), str(elf), "--no-data", "--output", str(destination / "gs.ir"),
                    "--emit-binary", str(module)], check=True, timeout=60)
    # Compile one shared package with the same single-worker fixture policy.
    subprocess.run(fixture_compiler_command([str(FIXTURES.lower_tool), str(module), "--threads", "1", "--opt", "O3", "--emit", "obj",
                    "--output", str(obj)]), check=True, timeout=600)
    subprocess.run([str(FIXTURES.link_tool), str(obj), "--output", str(package)], check=True, timeout=60)
    FIXTURES.gs_groups = []
    for group in range(9):
        group_directory = destination / str(group)
        group_directory.mkdir(exist_ok=True)
        env = dict(FIXTURES.env, REEMOTION_TEST_GS_HOST_ELF=str(package.resolve(strict=True)),
                   REEMOTION_TEST_GS_OUTPUT=str(FIXTURES.root / "tests/homebrew/homebrew-gs/expected.txt"),
                   REEMOTION_TEST_GS_GROUP=str(group), REEMOTION_TEST_GS_ARTIFACT_DIR=str(group_directory))
        FIXTURES.gs_groups.append(env)
    (destination / "gs-input.json").write_text(json.dumps({
        "groups": 9, "arguments": [["homebrew-gs", str(group)] for group in range(9)],
        "elf_sha256": hashlib.sha256(elf.read_bytes()).hexdigest(),
        "package_sha256": hashlib.sha256(package.read_bytes()).hexdigest(),
        "gs_tests_sha256": hashlib.sha256(FIXTURES.gs_tests.read_bytes()).hexdigest(),
    }, indent=2) + "\n")


class GsHomebrewTests(unittest.TestCase):
    def run_group(self, group, engine):
        env = dict(FIXTURES.gs_groups[group], REEMOTION_TEST_GS_ENGINE=engine)
        directory = Path(env["REEMOTION_TEST_GS_ARTIFACT_DIR"])
        result = subprocess.run([str(FIXTURES.gs_tests), "--no-colors",
                                 "--test-case=GS native FIFO and finish homebrew"],
                                env=env, capture_output=True, timeout=2160)
        (directory / f"gs.{engine}.doctest.txt").write_bytes(result.stdout + result.stderr)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


def gs_group_test(group, engine):
    def test(self):
        self.run_group(group, engine)
    return test


for _group in range(9):
    for _engine in ("auto", "interpreter"):
        setattr(GsHomebrewTests, f"test_gs_group_{_group}_{_engine}", gs_group_test(_group, _engine))


class GsModuleTests(unittest.TestCase):
    def run_module(self, module):
        executable = getattr(FIXTURES, f"gs_{module}_tests")
        result = subprocess.run([str(executable), "--no-colors"],
                                env=FIXTURES.env, capture_output=True, timeout=240)
        directory = FIXTURES.build / "test-results"
        directory.mkdir(exist_ok=True)
        (directory / f"gs-{module}.doctest.txt").write_bytes(result.stdout + result.stderr)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_gs_core(self):
        self.run_module("core")

    def test_gs_drawing(self):
        self.run_module("drawing")

    def test_gs_texture(self):
        self.run_module("texture")

    def test_gs_transfer(self):
        self.run_module("transfer")

    def test_gs_scanout(self):
        self.run_module("scanout")

    def test_gs_raster(self):
        self.run_module("raster")


class SdlPreparationTests(unittest.TestCase):
    def test_iop_runtime(self):
        subprocess.run([str(FIXTURES.iop_runtime_tests), "--no-colors"],
                       env=FIXTURES.env, check=True, timeout=60)

    def test_devices_ee_and_iop_offline(self):
        subprocess.run([str(FIXTURES.sdl_preparation_tests), "--no-colors",
                        "--test-case-exclude=SDL*"],
                       env=FIXTURES.env, check=True, timeout=180)
        directory = FIXTURES.iop_irx.parent
        for target in ("x86_64", "aarch64"):
            mode = 3
            subprocess.run([str(FIXTURES.llvm_opt), "-passes=verify", "-disable-output",
                            str(directory / f"{target}.{mode}.ll")], check=True, timeout=30)
            sections = subprocess.run([str(FIXTURES.llvm_readelf), "--sections", "--wide",
                                       str(directory / f"{target}.{mode}.o")],
                                      check=True, capture_output=True, text=True, timeout=30).stdout
            self.assertIn(".reemotion.iop.modules", sections)
            self.assertNotIn(".reemotion.ir ", sections)

    def test_iop_cli(self):
        directory = FIXTURES.iop_irx.parent
        obj, package = directory / "cli.o", directory / "cli.host.elf"
        result = subprocess.run(fixture_compiler_command([str(FIXTURES.lower_tool), str(FIXTURES.ps2ir),
                                 "--iop-irx", str(FIXTURES.iop_irx), "--emit", "obj", "--threads", "1",
                                 "--opt", "O3", "--output", str(obj)]), capture_output=True, timeout=60)
        self.assertEqual(result.returncode, 0, result.stderr)
        subprocess.run([str(FIXTURES.link_tool), str(obj), "--output", str(package)], check=True, timeout=30)
        for extra in (("--iop-irx",), ("--iop-irx", str(FIXTURES.iop_irx)),
                      ("--iop-irx", str(FIXTURES.iop_irx), "--iop-irx", str(FIXTURES.iop_irx))):
            result = subprocess.run(fixture_compiler_command([str(FIXTURES.lower_tool), str(FIXTURES.ps2ir), *extra]), capture_output=True, timeout=30)
            self.assertEqual(result.returncode, 2)

    def test_sdl_native_startup_and_absent_peer(self):
        directory = FIXTURES.graphical_elf.parent
        module = directory / "hello.ps2ir"
        subprocess.run([str(FIXTURES.ir_tool), str(FIXTURES.graphical_elf), "--no-data",
                        "--output", str(directory / "hello.ir"), "--emit-binary", str(module)], check=True, timeout=120)
        # Full SDL compilation coverage does not require expensive whole-module
        # optimization. EE/IOP fixtures use the normal O3 build.
        subprocess.run(fixture_compiler_command([str(FIXTURES.lower_tool), str(module), "--opt", "none", "--emit", "obj", "--threads", "1",
                        "--output", str(directory / "hello.none.o")]), check=True, timeout=600)
        subprocess.run([str(FIXTURES.link_tool), str(directory / "hello.none.o"),
                        "--output", str(directory / "hello.host.elf")], check=True, timeout=60)
        # Derive the actual polling range from this SDK build, then run with
        # a deterministic clock provider that cancels the native waiting loop.
        symbols = subprocess.run(["mips64r5900el-ps2-elf-readelf", "--symbols", "--wide",
                                  str(FIXTURES.graphical_elf)], check=True,
                                 capture_output=True, text=True, timeout=30).stdout
        env = FIXTURES.env.copy()
        env["REEMOTION_TEST_SDL_HOST_ELF"] = str((directory / "hello.host.elf").resolve(strict=True))
        for name, variable in (("sceSifInitCmd", "REEMOTION_TEST_SDL_WAIT_BEGIN"),
                               ("sceSifGetReg", "REEMOTION_TEST_SDL_GET_REG")):
            symbol = re.search(rf"^\s*\d+:\s*([0-9a-fA-F]+)\s+(\d+)\s+FUNC\s+GLOBAL\s+DEFAULT\s+\d+\s+{name}$",
                               symbols, re.MULTILINE)
            self.assertIsNotNone(symbol, f"SDK {name} is missing")
            env[variable] = str(int(symbol.group(1), 16))
            if name == "sceSifInitCmd":
                env["REEMOTION_TEST_SDL_WAIT_END"] = str(int(symbol.group(1), 16) + int(symbol.group(2)))
        result = subprocess.run([str(FIXTURES.sdl_preparation_tests), "--no-colors",
                                 "--test-case=SDL native*"],
                                env=env, capture_output=True, timeout=60)
        (directory / "hello.native.startup.doctest.txt").write_bytes(result.stdout + result.stderr)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        # The same freshly built native package now drives a real offscreen
        # Vulkan GS. Compare three consecutive full images to literal glyphs.
        result = subprocess.run([str(FIXTURES.gs_tests), "--no-colors",
                                 "--test-case=SDL*,GS VIF1 DIRECT*"],
                                env=env, capture_output=True, timeout=120)
        (directory / "hello.gs.doctest.txt").write_bytes(result.stdout + result.stderr)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


class EeThreadExecutionTests(unittest.TestCase):
    def test_native_first_thread_fixture(self):
        directory = FIXTURES.threads_elf.parent
        expected = (FIXTURES.root / "tests/homebrew/hello-reemotion-threads/expected.txt").read_bytes().replace(b"\n", b"\r\n")
        mode = "O3"
        for engine in ("auto", "interpreter"):
            with self.subTest(mode=mode, engine=engine):
                result = subprocess.run([str(FIXTURES.run_tool), str(directory / f"threads.{mode}.host.elf"), "--engine", engine, "--cop1", "enabled"], env=FIXTURES.env, capture_output=True, timeout=60)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertEqual(result.stdout, expected)
                (directory / f"threads.{mode}.{engine}.serial.txt").write_bytes(result.stdout)

    def test_aarch64_thread_object(self):
        directory = FIXTURES.threads_elf.parent
        output = directory / "threads.aarch64.O3.o"
        subprocess.run(fixture_compiler_command([str(FIXTURES.lower_tool), str(directory / "threads.ps2ir"), "--target", "aarch64", "--opt", "O3", "--emit", "obj", "--threads", "1", "--output", str(output)]), env=FIXTURES.env, check=True, timeout=120)
        symbols = subprocess.run([str(FIXTURES.llvm_readelf), "--symbols", "--wide", str(output)], capture_output=True, text=True, check=True, timeout=30).stdout
        self.assertIn("reemotion_lowered_m1", symbols)


class EeStartupExecutionTests(unittest.TestCase):
    def test_real_sdk_kernel_startup_native_first(self):
        directory = FIXTURES.sdk_startup_elf.parent
        link_map = (directory / "hello-reemotion-sdk-startup.map").read_text()
        self.assertIn("libkernel.a(memset.o)", link_map)
        self.assertNotIn("libc_a-memset.o", link_map)
        expected = (FIXTURES.root / "tests/homebrew/hello-reemotion-sdk-startup/expected.txt").read_bytes().replace(b"\n", b"\r\n")
        mode = "O3"
        for engine in ("auto", "interpreter"):
            with self.subTest(mode=mode, engine=engine):
                result = subprocess.run([str(FIXTURES.run_tool), str(directory / f"sdk-startup.{mode}.host.elf"), "--engine", engine, "--iop", "disabled"], env=FIXTURES.env, capture_output=True, timeout=60)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertEqual(result.stdout, expected)
                (directory / f"sdk-startup.{mode}.{engine}.serial.txt").write_bytes(result.stdout)

    def test_sdk_launch_arguments_native_first(self):
        directory = FIXTURES.sdk_startup_elf.parent
        expected = (FIXTURES.root / "tests/homebrew/hello-reemotion-sdk-startup/expected.txt").read_bytes().replace(b"\n", b"\r\n")
        expected = expected.replace(b"SDK argc actual=00000000 expected=00000000", b"SDK argc actual=00000004 expected=00000004")
        expected = expected.replace(b"SDK argv actual=00000000 expected=00000000", b"SDK argv actual=00000001 expected=00000001")
        mode = "O3"
        for engine in ("auto", "interpreter"):
            with self.subTest(mode=mode, engine=engine):
                result = subprocess.run([str(FIXTURES.run_tool), str(directory / f"sdk-startup.{mode}.host.elf"), "--engine", engine, "--iop", "disabled", "--", "ReEmotion", "two words", "", "--log-level"], env=FIXTURES.env, capture_output=True, timeout=60)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertEqual(result.stdout, expected)
                (directory / f"sdk-startup.args.{mode}.{engine}.serial.txt").write_bytes(result.stdout)
        package = directory / "sdk-startup.O3.host.elf"
        for arguments in (["x"] * 16, ["x" * 256], ["x" * 255, ""]):
            with self.subTest(invalid_arguments=arguments):
                result = subprocess.run([str(FIXTURES.run_tool), str(package), "--", *arguments], env=FIXTURES.env, capture_output=True, timeout=30)
                self.assertEqual(result.returncode, 2)
                self.assertEqual(result.stdout, b"")
                self.assertIn(b"EE launch argument", result.stderr)

    def test_crt0_services_native_first(self):
        directory = FIXTURES.startup_elf.parent
        expected = (FIXTURES.root / "tests/homebrew/hello-reemotion-startup/expected.txt").read_bytes().replace(b"\n", b"\r\n")
        mode = "O3"
        for engine in ("auto", "interpreter"):
            with self.subTest(mode=mode, engine=engine):
                result = subprocess.run([str(FIXTURES.run_tool), str(directory / f"startup.{mode}.host.elf"), "--engine", engine, "--iop", "disabled"], env=FIXTURES.env, capture_output=True, timeout=60)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertEqual(result.stdout, expected)
                (directory / f"startup.{mode}.{engine}.serial.txt").write_bytes(result.stdout)

    def test_aarch64_startup_object(self):
        for fixture, stem in ((FIXTURES.startup_elf, "startup"),
                              (FIXTURES.sdk_startup_elf, "sdk-startup")):
            directory = fixture.parent
            output = directory / f"{stem}.aarch64.O3.o"
            subprocess.run(fixture_compiler_command([str(FIXTURES.lower_tool), str(directory / f"{stem}.ps2ir"), "--target", "aarch64", "--opt", "O3", "--emit", "obj", "--threads", "1", "--output", str(output)]), env=FIXTURES.env, check=True, timeout=120)


def prepare_fixtures(environment, config, frontend_only=False, workers=1):
    root, build = environment.root, environment.build
    paths = json.loads((build / f"test-paths-{config}.json").read_text())
    # argv[0] selects multicall commands. Validate without resolving alias names.
    executables = {key: Path(value).absolute() for key, value in paths.items() if key != "vu_native_tests"}
    for executable in executables.values():
        executable.resolve(strict=True)
    elf = build_serial(environment)
    threads_directory = build_fixture(environment, "hello-reemotion-threads")
    threads_elf = (threads_directory / "hello-reemotion-threads.elf").resolve(strict=True)
    startup_directory = build_fixture(environment, "hello-reemotion-startup")
    startup_elf = (startup_directory / "hello-reemotion-startup.elf").resolve(strict=True)
    sdk_startup_directory = build_fixture(environment, "hello-reemotion-sdk-startup")
    sdk_startup_elf = (sdk_startup_directory / "hello-reemotion-sdk-startup.elf").resolve(strict=True)
    sif_directory = build_fixture(environment, "hello-reemotion-sif-dma")
    sif_elf = (sif_directory / "hello-reemotion-sif-dma.elf").resolve(strict=True)
    sif_rpc_directory = build_fixture(environment, "hello-reemotion-sif-rpc")
    sif_rpc_elf = (sif_rpc_directory / "hello-reemotion-sif-rpc.elf").resolve(strict=True)
    interrupts_directory = build_fixture(environment, "hello-reemotion-interrupts")
    interrupts_elf = (interrupts_directory / "hello-reemotion-interrupts.elf").resolve(strict=True)
    iop_irx = build_iop_fixture(environment)
    iop_server_irx = build_iop_suite(environment)
    tlb_directory = build_fixture(environment, "hello-reemotion-tlb")
    tlb_elf = (tlb_directory / "hello-reemotion-tlb.elf").resolve(strict=True)
    subprocess.run([str(executables["ir_tool"]), str(tlb_elf), "--output", str(tlb_directory / "tlb.ir"), "--emit-binary", str(tlb_directory / "tlb.ps2ir")], check=True, timeout=30)
    graphical_directory = build_fixture(environment, "hello-reemotion", (
        f"-DCMAKE_PREFIX_PATH={Path(os.environ['PS2SDK']) / 'ports'}",
    ))
    graphical_elf = (graphical_directory / "hello-reemotion.elf").resolve(strict=True)
    stub_bytes, stub_object = build_decode_stubs(environment)
    ee_directory = build_fixture(environment, "homebrew-ee")
    ee_elf = (ee_directory / "homebrew-ee.elf").resolve(strict=True)
    cop1_directory = build_fixture(environment, "hello-reemotion-cop1")
    cop1_elf = (cop1_directory / "hello-reemotion-cop1.elf").resolve(strict=True)
    vu0_elf = build_vu_homebrew(environment)
    vu_directory = vu0_elf.parent
    env = dict(os.environ, REEMOTION_TEST_ELF=str(elf), REEMOTION_TEST_EE_STUB_BYTES=str(stub_bytes))
    env["REEMOTION_TEST_EE_ELF"] = str(ee_elf)
    env["REEMOTION_TEST_EE_OUTPUT"] = str(root / "tests/homebrew/homebrew-ee/expected.txt")
    env["REEMOTION_TEST_VU1_BYTES"] = str(ee_directory / "vu1.bin")
    env["REEMOTION_TEST_EE_VU_PACKAGE"] = str(ee_directory / "ee-vu1.host.elf")
    env["REEMOTION_TEST_STARTUP_ELF"] = str(startup_elf)
    env["REEMOTION_TEST_STARTUP_OUTPUT"] = str(root / "tests/homebrew/hello-reemotion-startup/expected.txt")
    env["REEMOTION_TEST_SDK_STARTUP_ELF"] = str(sdk_startup_elf)
    env["REEMOTION_TEST_SDK_STARTUP_OUTPUT"] = str(root / "tests/homebrew/hello-reemotion-sdk-startup/expected.txt")
    env["REEMOTION_TEST_SIF_DMA_ELF"] = str(sif_elf)
    env["REEMOTION_TEST_SIF_DMA_OUTPUT"] = str(root / "tests/homebrew/hello-reemotion-sif-dma/expected.txt")
    env["REEMOTION_TEST_SIF_RPC_ELF"] = str(sif_rpc_elf)
    env["REEMOTION_TEST_SIF_RPC_OUTPUT"] = str(root / "tests/homebrew/hello-reemotion-sif-rpc/expected.txt")
    env["REEMOTION_TEST_INTERRUPTS_ELF"] = str(interrupts_elf)
    env["REEMOTION_TEST_INTERRUPTS_OUTPUT"] = str(root / "tests/homebrew/hello-reemotion-interrupts/expected.txt")
    env["REEMOTION_TEST_THREADS_ELF"] = str(threads_elf)
    env["REEMOTION_TEST_THREADS_OUTPUT"] = str(root / "tests/homebrew/hello-reemotion-threads/expected.txt")
    env["REEMOTION_TEST_IOP_IRX"] = str(iop_irx)
    env["REEMOTION_TEST_IOP_SERVER_IRX"] = str(iop_server_irx)
    env["REEMOTION_TEST_TLB_ELF"] = str(tlb_elf)
    env.update(REEMOTION_TEST_COP1_ELF=str(cop1_elf), REEMOTION_TEST_VU0_ELF=str(vu0_elf),
               REEMOTION_TEST_VU0_BYTES=str((vu_directory / "vector_add.bin").resolve(strict=True)),
               REEMOTION_TEST_VU0_PACKAGE_OUTPUT=str(vu_directory / "control.host.elf"),
               REEMOTION_TEST_VU0_CONTROL_CHANGED_OUTPUT=str(vu_directory / "ee-vu.changed.serial.txt"),
               REEMOTION_TEST_COP1_OUTPUT=str(root / "tests/homebrew/hello-reemotion-cop1/expected.txt"))
    for group in VU_GROUPS:
        if group != "smoke":
            key = "ARITH" if group == "arithmetic" else group.upper()
            env[f"REEMOTION_TEST_VU0_{key}_BYTES"] = str((vu_directory / f"{group}.bin").resolve(strict=True))
    result = subprocess.run([str(executables["elf_info"]), str(elf)], capture_output=True,
                            text=True, env=env, check=True, timeout=20)
    ps2ir = None
    cop1_ir = cop1_elf.parent / "cop1.ps2ir"
    subprocess.run([str(executables["ir_tool"]), str(cop1_elf), "--output", str(cop1_elf.parent / "cop1.ir"),
                    "--emit-binary", str(cop1_ir)], check=True, env=env, timeout=30)
    if not frontend_only:
        directory = vu_directory
        subprocess.run([str(executables["ir_tool"]), str(vu0_elf), "--no-data", "--discover-vu",
                        "--output", str(directory / "vu0.ir"), "--emit-binary", str(directory / "vu0.ps2ir")],
                       check=True, env=env, timeout=60)
        subprocess.run(fixture_compiler_command([str(executables["lower_tool"]), str(directory / "vu0.ps2ir"), "--vu-only",
                        "--opt", "O3", "--emit", "obj", "--output", str(directory / "vu0.O3.o")]),
                       check=True, env=env, timeout=120)
        # Block IDs are content-sorted across the suite, not tied to a test group.
        symbols = subprocess.run([str(executables["llvm_readelf"]), "--elf-output-style=GNU", "--symbols", "--wide",
                                  str(directory / "vu0.O3.o")], capture_output=True,
                                 text=True, check=True, timeout=30).stdout
        arith_size = (directory / "arithmetic.bin").stat().st_size
        entries = [fields[-1][:-6] for line in symbols.splitlines()
                   if len(fields := line.split()) == 8 and fields[2] == str(arith_size)
                   and re.fullmatch(r"reemotion_vu0_m1_b[0-9]+_v7_bytes", fields[-1])]
        if len(entries) != 1:
            raise RuntimeError("Expected one complete arithmetic block in the VU suite object")
        header = build / "generated/tests/vu_arithmetic_entry.hpp"
        header.parent.mkdir(parents=True, exist_ok=True)
        content = f"#define REEMOTION_TEST_VU_ARITH_ENTRY {entries[0]}\n"
        if not header.exists() or header.read_text() != content:
            header.write_text(content)
        subprocess.run([environment.cmake, "--build", str(build), "--config", config,
                        "--target", "reemotion_vu_native_tests", "--parallel", str(environment.jobs)],
                       check=True, timeout=120)
        executables["vu_native_tests"] = Path(paths["vu_native_tests"]).resolve(strict=True)
        version = subprocess.run([str(executables["llvm_opt"]), "--version"],
                                 capture_output=True, text=True, check=True, timeout=20)
        if "LLVM version 21." not in version.stdout:
            raise RuntimeError("LLVM lowering checks require opt from LLVM 21.x")
        ps2ir = elf.parent / "serial.ps2ir"
        base_env = dict(env)
        def prepare_serial():
            env = dict(base_env)
            subprocess.run([str(executables["ir_tool"]), str(elf), "--output", str(elf.parent / "serial.ir"),
                            "--emit-binary", str(ps2ir)], check=True, env=env, timeout=30)
            subprocess.run(fixture_compiler_command([str(executables["lower_tool"]), str(ps2ir), "--output", str(elf.parent / "serial.ll")]),
                           check=True, env=env, timeout=60)
            subprocess.run(fixture_compiler_command([str(executables["lower_tool"]), str(ps2ir), "--opt", "O3", "--output", str(elf.parent/"serial.O3.ll")]), check=True, env=env, timeout=60)
            for view, mode, name in (("aot-llvm", "none", "serial.aot.ll"),
                                     ("aot-llvm", "O3", "serial.aot.O3.ll"),
                                     ("stub-llvm", "none", "serial.stub.ll")):
                path = elf.parent / name
                subprocess.run(fixture_compiler_command([str(executables["lower_tool"]), str(ps2ir), "--emit", view,
                                "--opt", mode, "--output", str(path)]), check=True, env=env, timeout=60)
                subprocess.run([str(executables["llvm_opt"]), "-passes=verify", "-disable-output", str(path)],
                               check=True, capture_output=True, timeout=30)
            subprocess.run(fixture_compiler_command([str(executables["lower_tool"]), str(ps2ir), "--emit", "obj", "--threads", "1", "--opt", "O3", "--output", str(elf.parent/"serial.O3.o")]), check=True, env=env, timeout=60)
            subprocess.run([str(executables["link_tool"]), str(elf.parent/"serial.O3.o"), "--output", str(elf.parent/"serial.host.elf")], check=True, env=env, timeout=60)
            env["REEMOTION_TEST_HOST_ELF"] = str((elf.parent / "serial.host.elf").resolve(strict=True))
            return {key: value for key, value in env.items() if base_env.get(key) != value}

        def prepare_iop():
            env = dict(base_env)
            iop_directory = iop_server_irx.parent
            iop_module = iop_directory / "iop.ps2ir"
            subprocess.run([str(executables["ir_tool"]), str(iop_directory / "homebrew-iop.elf"),
                            "--no-data", "--output", str(iop_directory / "iop.ir"),
                            "--emit-binary", str(iop_module)], check=True, env=env, timeout=30)
            for suffix, inputs in (("native", ["--iop-irx", str(iop_server_irx)]),
                                   ("metadata", ["--iop-irx", str(iop_directory / "library.irx")]),
                                   ("scheduler", ["--iop-irx", str(iop_directory / "kernel.irx")]),
                                   ("fallback", [])):
                obj = iop_directory / f"iop.{suffix}.O3.o"
                package = iop_directory / f"iop.{suffix}.host.elf"
                subprocess.run(fixture_compiler_command([str(executables["lower_tool"]), str(iop_module), *inputs,
                                "--opt", "O3", "--emit", "obj", "--threads", "1", "--output", str(obj)]), check=True, env=env, timeout=120)
                subprocess.run([str(executables["link_tool"]), str(obj), "--output", str(package)], check=True, env=env, timeout=30)
                env[f"REEMOTION_TEST_IOP_{suffix.upper()}_HOST_ELF"] = str(package)
            env["REEMOTION_TEST_IOP_OUTPUT"] = str(root / "tests/homebrew/homebrew-iop/expected.txt")
            env["REEMOTION_TEST_IOP_DATA"] = str(iop_directory / "data")
            (iop_directory / "data").mkdir(exist_ok=True)
            return {key: value for key, value in env.items() if base_env.get(key) != value}

        def prepare_threads():
            env = dict(base_env)
            thread_ir = threads_directory / "threads.ps2ir"
            subprocess.run([str(executables["ir_tool"]), str(threads_elf), "--output", str(threads_directory / "threads.ir"), "--emit-binary", str(thread_ir)], check=True, env=env, timeout=30)
            mode = "O3"
            subprocess.run(fixture_compiler_command([str(executables["lower_tool"]), str(thread_ir), "--opt", mode, "--output", str(threads_directory / f"threads.{mode}.ll")]), check=True, env=env, timeout=120)
            obj = threads_directory / f"threads.{mode}.o"
            package = threads_directory / f"threads.{mode}.host.elf"
            subprocess.run(fixture_compiler_command([str(executables["lower_tool"]), str(thread_ir), "--opt", mode, "--emit", "obj", "--threads", "1", "--output", str(obj)]), check=True, env=env, timeout=120)
            subprocess.run([str(executables["link_tool"]), str(obj), "--output", str(package)], check=True, env=env, timeout=30)
            env["REEMOTION_TEST_THREADS_HOST_ELF"] = str((threads_directory / "threads.O3.host.elf").resolve(strict=True))
            return {key: value for key, value in env.items() if base_env.get(key) != value}

        def prepare_startup():
            env = dict(base_env)
            startup_ir = startup_directory / "startup.ps2ir"
            subprocess.run([str(executables["ir_tool"]), str(startup_elf), "--output", str(startup_directory / "startup.ir"), "--emit-binary", str(startup_ir)], check=True, env=env, timeout=30)
            mode = "O3"
            ll = startup_directory / f"startup.{mode}.ll"
            subprocess.run(fixture_compiler_command([str(executables["lower_tool"]), str(startup_ir), "--opt", mode, "--output", str(ll)]), check=True, env=env, timeout=120)
            subprocess.run([str(executables["llvm_opt"]), "-passes=verify", "-disable-output", str(ll)], check=True, timeout=30)
            obj = startup_directory / f"startup.{mode}.o"
            package = startup_directory / f"startup.{mode}.host.elf"
            subprocess.run(fixture_compiler_command([str(executables["lower_tool"]), str(startup_ir), "--opt", mode, "--emit", "obj", "--threads", "1", "--output", str(obj)]), check=True, env=env, timeout=120)
            subprocess.run([str(executables["link_tool"]), str(obj), "--output", str(package)], check=True, env=env, timeout=30)
            return {key: value for key, value in env.items() if base_env.get(key) != value}

        def prepare_sdk_startup():
            env = dict(base_env)
            sdk_startup_ir = sdk_startup_directory / "sdk-startup.ps2ir"
            subprocess.run([str(executables["ir_tool"]), str(sdk_startup_elf), "--no-data", "--output", str(sdk_startup_directory / "sdk-startup.ir"), "--emit-binary", str(sdk_startup_ir)], check=True, env=env, timeout=30)
            mode = "O3"
            ll = sdk_startup_directory / f"sdk-startup.{mode}.ll"
            subprocess.run(fixture_compiler_command([str(executables["lower_tool"]), str(sdk_startup_ir), "--opt", mode, "--output", str(ll)]), check=True, env=env, timeout=120)
            subprocess.run([str(executables["llvm_opt"]), "-passes=verify", "-disable-output", str(ll)], check=True, timeout=30)
            obj = sdk_startup_directory / f"sdk-startup.{mode}.o"
            package = sdk_startup_directory / f"sdk-startup.{mode}.host.elf"
            subprocess.run(fixture_compiler_command([str(executables["lower_tool"]), str(sdk_startup_ir), "--opt", mode, "--emit", "obj", "--threads", "1", "--output", str(obj)]), check=True, env=env, timeout=120)
            subprocess.run([str(executables["link_tool"]), str(obj), "--output", str(package)], check=True, env=env, timeout=30)
            env["REEMOTION_TEST_SDK_STARTUP_HOST_ELF"] = str((sdk_startup_directory / "sdk-startup.O3.host.elf").resolve(strict=True))
            return {key: value for key, value in env.items() if base_env.get(key) != value}

        def prepare_sif():
            env = dict(base_env)
            sif_ir = sif_directory / "sif.ps2ir"
            subprocess.run([str(executables["ir_tool"]), str(sif_elf), "--output", str(sif_directory / "sif.ir"), "--emit-binary", str(sif_ir)], check=True, env=env, timeout=30)
            mode = "O3"
            ll = sif_directory / f"sif.{mode}.ll"
            subprocess.run(fixture_compiler_command([str(executables["lower_tool"]), str(sif_ir), "--opt", mode, "--output", str(ll)]), check=True, env=env, timeout=120)
            subprocess.run([str(executables["llvm_opt"]), "-passes=verify", "-disable-output", str(ll)], check=True, timeout=30)
            obj = sif_directory / f"sif.{mode}.o"
            package = sif_directory / f"sif.{mode}.host.elf"
            subprocess.run(fixture_compiler_command([str(executables["lower_tool"]), str(sif_ir), "--opt", mode, "--emit", "obj", "--threads", "1", "--output", str(obj)]), check=True, env=env, timeout=120)
            subprocess.run([str(executables["link_tool"]), str(obj), "--output", str(package)], check=True, env=env, timeout=30)
            env["REEMOTION_TEST_SIF_DMA_HOST_ELF"] = str((sif_directory / "sif.O3.host.elf").resolve(strict=True))
            return {key: value for key, value in env.items() if base_env.get(key) != value}

        def prepare_sif_rpc():
            env = dict(base_env)
            sif_rpc_ir = sif_rpc_directory / "sif-rpc.ps2ir"
            subprocess.run([str(executables["ir_tool"]), str(sif_rpc_elf), "--no-data", "--output", str(sif_rpc_directory / "sif-rpc.ir"), "--emit-binary", str(sif_rpc_ir)], check=True, env=env, timeout=30)
            for target in ("x86_64", "aarch64"):
                mode = "O3"
                name = f"sif-rpc.{mode}" if target == "x86_64" else f"sif-rpc.{target}.{mode}"
                ll = sif_rpc_directory / f"{name}.ll"
                subprocess.run(fixture_compiler_command([str(executables["lower_tool"]), str(sif_rpc_ir), "--target", target, "--opt", mode, "--output", str(ll)]), check=True, env=env, timeout=120)
                subprocess.run([str(executables["llvm_opt"]), "-passes=verify", "-disable-output", str(ll)], check=True, timeout=30)
                obj = sif_rpc_directory / f"{name}.o"
                subprocess.run(fixture_compiler_command([str(executables["lower_tool"]), str(sif_rpc_ir), "--target", target, "--opt", mode, "--emit", "obj", "--threads", "1", "--output", str(obj)]), check=True, env=env, timeout=120)
                if target == "x86_64":
                    subprocess.run([str(executables["link_tool"]), str(obj), "--output", str(sif_rpc_directory / f"{name}.host.elf")], check=True, env=env, timeout=30)
            env["REEMOTION_TEST_SIF_RPC_HOST_ELF"] = str((sif_rpc_directory / "sif-rpc.O3.host.elf").resolve(strict=True))
            return {key: value for key, value in env.items() if base_env.get(key) != value}

        def prepare_interrupts():
            env = dict(base_env)
            interrupts_ir = interrupts_directory / "interrupts.ps2ir"
            subprocess.run([str(executables["ir_tool"]), str(interrupts_elf), "--output", str(interrupts_directory / "interrupts.ir"), "--emit-binary", str(interrupts_ir)], check=True, env=env, timeout=30)
            for target in ("x86_64", "aarch64"):
                mode = "O3"
                name = f"interrupts.{mode}" if target == "x86_64" else f"interrupts.{target}.{mode}"
                ll = interrupts_directory / f"{name}.ll"
                subprocess.run(fixture_compiler_command([str(executables["lower_tool"]), str(interrupts_ir), "--target", target, "--opt", mode, "--output", str(ll)]), check=True, env=env, timeout=120)
                subprocess.run([str(executables["llvm_opt"]), "-passes=verify", "-disable-output", str(ll)], check=True, timeout=30)
                obj = interrupts_directory / f"{name}.o"
                subprocess.run(fixture_compiler_command([str(executables["lower_tool"]), str(interrupts_ir), "--target", target, "--opt", mode, "--emit", "obj", "--threads", "1", "--output", str(obj)]), check=True, env=env, timeout=120)
                if target == "x86_64":
                    subprocess.run([str(executables["link_tool"]), str(obj), "--output", str(interrupts_directory / f"{name}.host.elf")], check=True, env=env, timeout=30)
            env["REEMOTION_TEST_INTERRUPTS_HOST_ELF"] = str((interrupts_directory / "interrupts.O3.host.elf").resolve(strict=True))
            return {key: value for key, value in env.items() if base_env.get(key) != value}

        def prepare_ee_vu():
            env = dict(base_env)
            module, obj, package = (vu_directory / name for name in
                                    ("ee-vu.ps2ir", "ee-vu.O3.o", "ee-vu.host.elf"))
            subprocess.run([str(executables["ir_tool"]), str(vu0_elf), "--output", str(vu_directory / "ee-vu.ir"),
                            "--emit-binary", str(module)], check=True, env=env, timeout=60)
            subprocess.run(fixture_compiler_command([str(executables["lower_tool"]), str(module), "--include-vu", "--opt", "O3", "--emit", "obj", "--threads", "1",
                            "--output", str(obj)]), check=True, env=env, timeout=120)
            subprocess.run([str(executables["link_tool"]), str(obj), "--output", str(package)], check=True, env=env, timeout=30)
            env["REEMOTION_TEST_VU0_HOST_ELF"] = str(package.resolve(strict=True))
            env["REEMOTION_TEST_VU0_OUTPUT"] = str(root / "tests/homebrew/homebrew-vu0/expected.txt")
            return {key: value for key, value in env.items() if base_env.get(key) != value}

        tasks = [prepare_serial, prepare_iop, prepare_threads, prepare_startup, prepare_sdk_startup, prepare_sif, prepare_sif_rpc, prepare_interrupts, prepare_ee_vu]
        for prepared_env in run_preparation_tasks(tasks, workers):
            env.update(prepared_env)
    return SimpleNamespace(root=root, build=build, elf=elf, iop_irx=iop_irx, tlb_elf=tlb_elf, threads_elf=threads_elf, startup_elf=startup_elf, sdk_startup_elf=sdk_startup_elf, graphical_elf=graphical_elf, stub_bytes=stub_bytes,
                           stub_object=stub_object, env=env, metadata=json.loads(result.stdout),
                           ps2ir=ps2ir, ee_elf=ee_elf, cop1_elf=cop1_elf, cop1_ir=cop1_ir, vu0_elf=vu0_elf, 
                           vu_full_fixtures=(vu0_elf,),
                           frontend_only=frontend_only, jobs=environment.jobs, **executables)


def run_tsan(args):
    """Build host and compiler concurrency tests without PS2DEV/guest execution."""
    root = Path(__file__).resolve().parents[1]
    build = args.build_dir.resolve().with_name(args.build_dir.name + "-tsan-concurrency")
    build.mkdir(parents=True, exist_ok=True)
    cmake = shutil.which("cmake")
    if not cmake:
        raise RuntimeError("CMake must be available on PATH")
    options = ["-DCMAKE_BUILD_TYPE=Debug", "-DREEMOTION_BUILD_TESTS=ON",
               "-DREEMOTION_ENABLE_TSAN=ON", "-DREEMOTION_ENABLE_SANITIZERS=OFF"]
    # Preserve selected tools and platform SDK hints, not ordinary build flags
    # or generated artifacts. A separate cache keeps sanitizers isolated.
    cache = args.build_dir.resolve() / "CMakeCache.txt"
    if cache.is_file():
        for line in cache.read_text().splitlines():
            key = line.split(":", 1)[0]
            if key in ("CMAKE_C_COMPILER", "CMAKE_CXX_COMPILER", "LLVM_DIR",
                       "X_INCLUDEDIR", "REEMOTION_BITCODE_CLANG", "REEMOTION_ENABLE_PROFILING") or key.startswith("FETCHCONTENT_SOURCE_DIR_"):
                if "=" in line and line.split("=", 1)[1]:
                    options.append("-D" + key + "=" + line.split("=", 1)[1])
    subprocess.run([cmake, "-S", str(root), "-B", str(build), *options],
                   check=True, timeout=240)
    subprocess.run([cmake, "--build", str(build), "--config", "Debug",
                    "--parallel", str(args.jobs), "--target", "reemotion_host_application_tests",
                    "reemotion_aot_parallel_tests"],
                   check=True, timeout=600)
    paths = json.loads((build / "test-paths-Debug.json").read_text())
    env = dict(os.environ, SDL_VIDEODRIVER="dummy")
    # Do not inherit suppressions or nonfatal settings that could hide a race.
    env["TSAN_OPTIONS"] = "halt_on_error=1:exitcode=66"
    executables = []
    for key in ("host_application_tests", "aot_parallel_tests"):
        executable = Path(paths[key])
        if not executable.is_file():
            raise RuntimeError(f"Missing TSAN test executable: {key}")
        executables.append(executable)
    def run(executable):
        subprocess.run([str(executable), "--no-colors"], cwd=build,
                       env=env, check=True, timeout=180)
    if args.disable_parallel:
        for executable in executables:
            run(executable)
    else:
        with concurrent.futures.ThreadPoolExecutor(max_workers=min(available_test_cpus(), len(executables))) as pool:
            # Subprocesses own the test threads; this pool only waits for them.
            list(pool.map(run, executables))
    return 0


def main():
    # Negative guest/native tests deliberately abort. Keep their diagnostics
    # without writing a full core image for each expected child failure.
    _, core_hard_limit = resource.getrlimit(resource.RLIMIT_CORE)
    resource.setrlimit(resource.RLIMIT_CORE, (0, core_hard_limit))
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", type=Path, default=Path(__file__).resolve().parents[1] / "build")
    parser.add_argument("--config", default="Debug", choices=("Debug", "Release", "RelWithDebInfo", "MinSizeRel", ""))
    parser.add_argument("--jobs", type=int, default=2, help="CMake build parallelism only")
    parser.add_argument("--disable-parallel", action="store_true",
                        help="Run test groups serially instead of using available CPUs")
    parser.add_argument("--suite", choices=("all", "frontend", "unit"), default="all",
                        help="frontend runs input tests; unit also runs supported synthetic lowering/linker/loader tests; all includes real serial code generation")
    parser.add_argument("-k", dest="test_pattern", help="Run tests whose full name contains this text (or matches a glob)")
    parser.add_argument("--tsan", action="store_true",
                        help="Build and run host/SDL and compiler concurrency tests under TSAN in a separate Debug directory")
    args = parser.parse_args()
    if args.jobs < 1:
        parser.error("--jobs must be positive")
    try:
        if args.tsan:
            return run_tsan(args)
        environment = build_environment(args.build_dir, args.jobs)
        build_host(environment, args.config)
        os.chdir(environment.build)  # Default tool logs stay under the host build.
        global FIXTURES
        FIXTURES = prepare_fixtures(environment, args.config, args.suite == "frontend",
                                    1 if args.disable_parallel else available_test_cpus())
    except (OSError, RuntimeError, KeyError, subprocess.SubprocessError, ValueError) as error:
        print(f"Test preparation failed: {error}", file=sys.stderr)
        return 1
    classes = [Ps2ElfTests, EeDecodeTests, Ps2IrTests, ArithmeticHomebrewTests, VuExecutionTests]
    if args.suite != "frontend":
        classes.extend([HostLinkerUnitTests, SerialRuntimeTests, InterpreterTests, HostApplicationTests, AotParallelTests])
    if args.suite != "frontend":
        classes.extend([SharedTemplateTests, SerialRuntimeCliTests, EeOverlayTests, EeMmiExecutionTests, ArithmeticExecutionTests, VuPrecompileTests, VuFullExecutionTests, GsModuleTests, GsHomebrewTests, SdlPreparationTests, EeThreadExecutionTests, EeStartupExecutionTests])
    if args.suite == "unit":
        classes.append(NativeInfrastructureTests)
    if args.suite == "all":
        classes.extend([LlvmLoweringTests, HostPackageTests])
    loader = unittest.TestLoader()
    if args.test_pattern:
        loader.testNamePatterns = [args.test_pattern if "*" in args.test_pattern
                                   else f"*{args.test_pattern}*"]
    suite = unittest.TestSuite(loader.loadTestsFromTestCase(cls) for cls in classes)
    needs_gs = any(isinstance(test, GsHomebrewTests)
                   for class_suite in suite for test in class_suite)
    if needs_gs:
        try:
            prepare_gs_fixture()
        except (OSError, RuntimeError, subprocess.SubprocessError) as error:
            print(f"GS preparation failed: {error}", file=sys.stderr)
            return 1
    selected_gs = sum(isinstance(test, GsHomebrewTests) for class_suite in suite for test in class_suite)
    if not args.disable_parallel:
        status = run_parallel_tests(suite, available_test_cpus())
    else:
        print("Parallel test execution disabled", flush=True)
        result = unittest.TextTestRunner(verbosity=2).run(suite)
        status = 0 if result.wasSuccessful() else 1
    if status == 0 and selected_gs == 18:
        try:
            check_gs_group_coverage()
        except (OSError, ValueError, KeyError, RuntimeError) as error:
            print(f"GS coverage failed: {error}", file=sys.stderr)
            return 1
    return status



if __name__ == "__main__":
    raise SystemExit(main())

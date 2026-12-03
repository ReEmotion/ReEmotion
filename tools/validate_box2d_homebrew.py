#!/usr/bin/env python3
"""Opt-in Play! Vulkan reference for the standalone Box2D PS2 port.

Uses a single debugger session and preserves paced whole-VM measurements.
Guest Count observations do not establish physical EE/GS performance.
"""

import argparse
import base64
import hashlib
import importlib.util
import json
import math
import os
from pathlib import Path
import re
import shutil
import socket
import struct
import subprocess
import sys
import time
import xml.etree.ElementTree as ET
import zlib

from validate_serial_homebrew import require
from validate_gs_homebrew import pixel_offset, stats


def inspect(elf):
    data = elf.read_bytes()
    require(data[:7] == b"\x7fELF\x01\x01\x01", "Expected little-endian ELF32")
    h = struct.unpack_from("<16sHHIIIIIHHHHHH", data)
    require(h[1:4] == (2, 8, 1) and h[9] == 32, "Expected MIPS ET_EXEC")
    segments = []
    for i in range(h[10]):
        kind, offset, va, _, filesz, memsz, _, _ = struct.unpack_from(
            "<8I", data, h[5] + i * h[9])
        if kind == 1:
            require(filesz <= memsz and offset + filesz <= len(data),
                    "Invalid ELF segment")
            segments.append((va, data[offset:offset + filesz]))
    prefix = "mips64r5900el-ps2-elf-"
    require(not subprocess.check_output([prefix + "nm", "-u", str(elf)]).strip(),
            "ELF has undefined symbols")
    symbols = {}
    for line in subprocess.check_output([prefix + "nm", "-n", str(elf)], text=True).splitlines():
        fields = line.split()
        if len(fields) == 3:
            symbols[fields[2]] = int(fields[0], 16)
    for name in ("box_ready", "box_complete", "box_done", "box_control",
                 "box_samples", "box_states"):
        require(name in symbols, "Missing symbol: " + name)
    return data, h[4], segments, symbols


def host_reference(binary, output):
    text = subprocess.check_output([str(binary.resolve(strict=True))], text=True, timeout=30)
    (output / "host-reference.txt").write_text(text)
    require(text.endswith("Box2D reference COMPLETE\n"), "Host reference failed")
    result = {}
    for line in text.splitlines():
        if line.startswith("CASE "):
            count = int(re.search(r"bodies=(\d+)", line)[1])
            result[count] = []
        elif line.startswith("BODY "):
            result[count].append([float(v) for v in line.split()[2:]])
    require({n: len(v) for n, v in result.items()} == {64: 64, 128: 128, 256: 256},
            "Incomplete host states")
    return result


def readback(client, directory, base, states):
    client.gs_dump(directory / "gs-ram.json")
    snapshot = json.loads((directory / "gs-ram.json").read_text())
    data = base64.b64decode(snapshot["ram"]["data"], validate=True)
    require(len(data) == 4194304, "Incomplete GS RAM snapshot")
    palette = {bytes(v) for v in [(236, 184, 88, 128), (96, 216, 160, 128),
                                  (112, 148, 216, 128), (224, 120, 116, 128)]}
    background, wall = bytes((20, 24, 28, 128)), bytes((80, 128, 160, 128))
    allowed = palette | {background, wall}
    rgba, counts = bytearray(), {"body_pixels": 0, "unexpected_pixels": 0}
    for y in range(448):
        for x in range(640):
            offset = base + pixel_offset(x, y)
            pixel = data[offset:offset + 4]
            rgba.extend(pixel)
            counts["body_pixels"] += pixel in palette
            counts["unexpected_pixels"] += pixel not in allowed
    missed = []
    for i, state in enumerate(states):
        x, y = int(320 + state[0] * 22), int(412 - state[1] * 22)
        require(0 <= x < 640 and 0 <= y < 448, "Body center is off-screen")
        offset = base + pixel_offset(x, y)
        if data[offset:offset + 4] not in palette:
            missed.append(i)
    counts["body_centers_missing"] = missed
    counts["rgba_sha256"] = hashlib.sha256(rgba).hexdigest()
    (directory / "framebuffer.rgba").write_bytes(rgba)
    # Encode the native GS readback independently of display deinterlacing.
    def chunk(kind, payload):
        return (struct.pack(">I", len(payload)) + kind + payload
                + struct.pack(">I", zlib.crc32(kind + payload)))
    rows = b"".join(b"\0" + rgba[y * 2560:(y + 1) * 2560] for y in range(448))
    png = (b"\x89PNG\r\n\x1a\n"
           + chunk(b"IHDR", struct.pack(">IIBBBBB", 640, 448, 8, 6, 0, 0, 0))
           + chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))
    (directory / "framebuffer.png").write_bytes(png)
    client.screenshot(directory / "screen.png")
    require(counts["unexpected_pixels"] == 0 and not missed
            and counts["body_pixels"] > len(states) * 100,
            "Framebuffer validation failed: " + json.dumps(counts))
    return counts


def validate(args):
    elf = args.elf.resolve(strict=True)
    data, entry, segments, symbols = inspect(elf)
    output = args.output_dir.resolve()
    output.mkdir(parents=True, exist_ok=True)
    require(not (output / "report.json").exists(), "Choose a new evidence directory")
    host = host_reference(args.reference, output)
    spec = importlib.util.spec_from_file_location("playdebug", args.client.resolve(strict=True))
    module = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = module
    spec.loader.exec_module(module)
    binary = shutil.which(args.play)
    require(binary is not None, "Play! not found")
    binary = str(Path(binary).resolve())
    (output / "portable.txt").touch()
    config = output / "Play Data Files"
    config.mkdir(exist_ok=True)
    root = ET.Element("Config")
    for name, kind, value in [
            ("video.gshandler", "integer", "1"),
            ("ps2.limitframerate", "boolean", "true"),
            ("ui.showexitconfirmation", "boolean", "false"),
            ("ui.allowbackgroundrun", "boolean", "true")]:
        ET.SubElement(root, "Preference", Name=name, Type=kind, Value=value)
    ET.ElementTree(root).write(config / "config.xml", encoding="utf-8")
    env = dict(os.environ, QT_QPA_PLATFORM="xcb", XDG_CONFIG_HOME=str(output))
    with socket.socket() as probe:
        probe.bind(("127.0.0.1", args.port))
    report = {"passed": False, "elf_sha256": hashlib.sha256(data).hexdigest(),
              "reference": subprocess.check_output([binary, "--version"], text=True, env=env).strip(),
              "frame_limiter_enabled": True, "cases": [],
              "timing_scope": "Emulated Count and paced whole-VM host time; not physical PS2 or RK3566 performance"}

    def save():
        (output / "report.json").write_text(json.dumps(report, indent=2) + "\n")

    with (output / "runtime.log").open("wb") as log:
        process = subprocess.Popen([binary, "--remote-debug", f"127.0.0.1:{args.port}",
                                    "--elf", str(elf)], cwd=output, env=env,
                                   stdout=log, stderr=subprocess.STDOUT)
        client = None
        try:
            deadline = time.monotonic() + 20
            while True:
                require(process.poll() is None, "Play! exited; inspect runtime.log")
                try:
                    client = module.Client(port=args.port, timeout=30)
                    break
                except ConnectionRefusedError:
                    require(time.monotonic() < deadline, "Debugger did not start")
                    time.sleep(0.1)
            with client:
                require(client.status()["program"] == elf.name, "Wrong program")
                require(client.hello["renderer"] == "vulkan", "Vulkan is not active")
                require(int(client.elf_header()["entry"], 16) == entry, "Wrong entry")
                report["hello"] = client.hello
                for address, payload in segments:
                    for offset in range(0, len(payload), 65536):
                        chunk = payload[offset:offset + 65536]
                        require(client.memory_read(address + offset, len(chunk)) == chunk,
                                "Loaded ELF bytes differ")
                for name in ("box_ready", "box_complete", "box_done"):
                    client.breakpoints_add(cpu="ee", address=hex(symbols[name]))

                def stop_at(name):
                    event = client.wait_event("stopped", timeout=args.timeout,
                                              predicate=lambda e: e["data"].get("reason") == "breakpoint")
                    pc = int(event["data"]["stopped_pc"], 16)
                    require(pc == symbols[name], "Unexpected stop at " + hex(pc))

                def control():
                    return struct.unpack("<12I", client.memory_read(symbols["box_control"], 48))

                baselines = {}
                for index in range(6):
                    client.resume()
                    stop_at("box_ready")
                    fields = control()
                    count, render = (64, 128, 256)[index // 2], index % 2
                    require(fields[:5] == (index, count, render, 60, 0)
                            and fields[6] == 0, "Unexpected scene parameters")
                    print(f"Running bodies={count} render={render}", flush=True)
                    begin = time.monotonic()
                    client.resume()
                    stop_at("box_complete")
                    elapsed = time.monotonic() - begin
                    fields = control()
                    require(fields[4] == 60 and fields[6] == 0 and fields[8] > 0,
                            "Incomplete scene or missing contacts")
                    raw = client.memory_read(symbols["box_samples"], 60 * 28)
                    rows = list(struct.iter_unpack("<7I", raw))
                    state_bytes = client.memory_read(symbols["box_states"], count * 28)
                    states = list(struct.iter_unpack("<7f", state_bytes))
                    require(all(all(math.isfinite(v) for v in s) and -11 < s[0] < 11
                                and -0.1 < s[1] < 24 for s in states), "Invalid body state")
                    case = {"index": index, "bodies": count, "render": bool(render),
                            "frames": 60, "ticks_per_vblank": fields[5],
                            "state_hash": f"{fields[7]:08x}", "contacts": fields[8],
                            "allocated_bytes": fields[9], "packet_qwords": fields[11],
                            "host_seconds": elapsed, "host_workload_fps": 60 / elapsed,
                            "samples": rows, "states": states}
                    for column, name in enumerate(("step", "build", "dma", "finish", "wait")):
                        case[name + "_ticks"] = stats([r[column] for r in rows])
                    errors = [math.hypot(a[0] - b[0], a[1] - b[1])
                              for a, b in zip(states, host[count])]
                    case["host_comparison"] = {"position_rms_m": math.sqrt(sum(e * e for e in errors) / count),
                                               "position_max_m": max(errors),
                                               "scope": "Diagnostic only; not a cross-ISA bitwise determinism guarantee"}
                    if not render:
                        baselines[count] = (state_bytes, [r[6] for r in rows])
                    else:
                        require((state_bytes, [r[6] for r in rows]) == baselines[count],
                                "Rendering changed physics state or frame hashes")
                        directory = output / f"bodies-{count}"
                        directory.mkdir()
                        case["framebuffer"] = readback(client, directory, fields[10], states)
                    report["cases"].append(case)
                    save()
                    print(f"Completed bodies={count} render={render}; contacts={fields[8]} "
                          f"hash={fields[7]:08x}; paced host fps={60 / elapsed:.2f}", flush=True)
                client.resume()
                stop_at("box_done")
                serial = base64.b64decode(client.logs_read(channel="stdout", offset=0,
                                                           size=65536)["data"], validate=True)
                (output / "serial.txt").write_bytes(serial)
                require(serial.endswith(b"Box2D PS2 COMPLETE\r\n"), "Missing serial completion")
                case_index, samples = -1, []
                for line in serial.decode("ascii").splitlines():
                    if line.startswith("CASE "):
                        case_index += 1
                    elif line.startswith("SAMPLE "):
                        values = [int(v, 16) for v in re.findall(r"=([0-9a-fA-F]+)", line)]
                        require(len(values) == 8 and 0 <= case_index < 6,
                                "Malformed serial sample")
                        require(values[1:] == list(report["cases"][case_index]["samples"][values[0]]),
                                "Serial sample differs from captured RAM")
                        samples.append((case_index, values[0]))
                require(len(samples) == 360 and len(set(samples)) == 360,
                        "Missing serial samples")
                require(control()[6] == 0 and b"ASSERT" not in serial and b"FAIL" not in serial,
                        "Guest reported failure")
                report["passed"] = True
                save()
                print("PASS: Box2D PS2, six cases, 360 serial samples, matching paired physics states, Vulkan readback")
        except BaseException as error:
            report["error"] = str(error)
            if client is not None:
                try:
                    report["failure_status"] = client.status()
                except Exception:
                    pass
            save()
            raise
        finally:
            process.terminate()
            try:
                process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait(timeout=5)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--elf", type=Path, required=True)
    parser.add_argument("--reference", type=Path, required=True)
    parser.add_argument("--client", type=Path, required=True)
    parser.add_argument("--output-dir", type=Path, required=True)
    parser.add_argument("--play", default="Play")
    parser.add_argument("--port", type=int, default=28051)
    parser.add_argument("--timeout", type=float, default=120)
    validate(parser.parse_args())

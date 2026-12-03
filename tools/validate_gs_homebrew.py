#!/usr/bin/env python3
"""Explicit manual Play! Vulkan / PCSX2 reference runs for grouped GS fixtures.

This is not part of the normal regression runner. Guest Count and FINISH timing
are retained as emulator observations, not physical GS performance estimates.
"""

import argparse
import base64
import hashlib
import importlib.util
import json
import os
import resource
from pathlib import Path
import shutil
import socket
import statistics
import struct
import subprocess
import sys
import time
import xml.etree.ElementTree as ET
import zlib
import re

from validate_serial_homebrew import inspect_elf, require


NAMES = ["untextured_alpha", "sampled_alpha", "gs_blend", "gs_mask_date"]
WIDTH, HEIGHT, DEPTH_BASE = 640, 448, 0x120000

# Test-only GSState::Freeze encoding for the inspected PCSX2 revision. This is
# not a product format or a converter for arbitrary emulator save states.
PCSX2_REVISION = "3c8df07e8e367caef8386fd949d6ca44bf2f7ad0"


def pcsx2_dump(path, packets, width=64, height=64, color_psm=0, read_qwc=0,
               initial_vram=None, private_registers=None, field_sequence=(0, 1, 0, 1),
               scan_steps=None, observation_reads=()):
    require(0 < width <= 640 and width % 64 == 0 and 0 < height <= 448,
            "Invalid reference extent")
    require(len(packets) <= 1048576 and len(packets) % 16 == 0,
            "Invalid reference GIF stream")
    require(initial_vram is None or len(initial_vram) == 4194304,
            "Invalid controlled initial VRAM")
    require(0 < len(field_sequence) <= 8 and all(f in (0, 1) for f in field_sequence),
            "Invalid controlled field sequence")
    # Fifteen global registers, two twelve-register contexts, current vertex,
    # obsolete GIFReg, transfer cursor, version9 transfer state, VRAM, four
    # inactive GIF paths and the temporary Q. WriteState adds no host padding.
    global_regs = [0, 1, 0, 0, 128 << 32, 0, 0, 0, 1, 0, 0, 3, 0, 0, 0]
    context = [0, 0, 0, 0, 0, 0, (width - 1) << 16 | (height - 1) << 48,
               0, 0, 0, (width // 64) << 16, 0x30 << 24 | 1 << 32]
    state = bytearray(struct.pack('<I', 9))
    state += struct.pack('<15Q', *global_regs)
    state += struct.pack('<24Q', *(context * 2))
    state += struct.pack('<QQIIQ', 0x3f80000000000000, 0, 0, 0, 0)
    state += bytes(8) + struct.pack('<2i', 0, 0)
    state += struct.pack('<2i3Q4i3i?', 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, False)
    state += initial_vram if initial_vram is not None else bytes(4194304)
    state += bytes(4 * (16 + 4)) + struct.pack('<f', 1)
    private = bytearray(8192)
    struct.pack_into('<Q', private, 0x1000, 0x1b004000)
    for offset, value in ((0, 1), (0x10, 2 << 13), (0x70, (width // 64) << 9 | (color_psm & 15) << 15),
                          (0x80, (width - 1) << 32 | (height - 1) << 44)):
        struct.pack_into('<Q', private, offset, value)
    for offset, value in (private_registers or {}).items():
        require(offset in range(0, 0xf0, 16) and 0 <= value <= 0xffffffffffffffff,
                "Invalid controlled privileged register")
        struct.pack_into('<Q', private, offset, value)
    def apply_step(step, enabled):
        require(len(step['private']) == 15, 'Invalid controlled scan register count')
        for n, value in enumerate(step['private']):
            require(0 <= value <= 0xffffffffffffffff, 'Invalid controlled scan register value')
            struct.pack_into('<Q', private, n * 16, value if n != 13 else enabled)
    def emit_field(field):
        # The pinned replayer ignores the VSync packet's stored field byte.
        # MTGS copies CSR.FIELD from the immediately preceding register image.
        csr = struct.unpack_from('<Q', private, 0x1000)[0]
        struct.pack_into('<Q', private, 0x1000, (csr & ~0x2000) | field << 13)
        return b'\x03' + private + bytes((1, field))
    if scan_steps:
        require(0 < len(scan_steps) <= 3, 'Invalid controlled scan step count')
        apply_step(scan_steps[0], 0)
    header = struct.pack('<9I', 9, len(state), 36, 0, 0, 0, 0, 36, 0)
    output = bytearray(struct.pack('<II', 0xffffffff, len(header)) + header + state + private)
    if scan_steps:
        at, field = 0, 0
        for step in scan_steps:
            end, active, guards = step['end_bytes'], step['fields'] & 255, step['fields'] >> 8
            require(at <= end < len(packets) and end % 16 == 0 and
                    active in (1, 2) and guards in (0, 1, 2), 'Invalid controlled scan schedule')
            apply_step(step, 0)
            output += b'\x03' + private
            if end > at:
                output += struct.pack('<BBI', 0, 3, end - at) + packets[at:end]
            at = end
            for f in (() if not guards else (0,) if guards == 1 else (1, 0)):
                output += emit_field(f)
                field = f
            apply_step(step, step['private'][13])
            for _ in range(active):
                field = field ^ 1 if step['private'][2] & 1 else 0
                output += emit_field(field)
        output += struct.pack('<BBI', 0, 3, len(packets) - at) + packets[at:]
        if read_qwc:
            output += struct.pack('<BI', 2, read_qwc)
    else:
        # Earlier controlled cases retain four identical complete frames.
        for field in field_sequence:
            output += struct.pack('<BBI', 0, 3, len(packets)) + packets
            if read_qwc:
                output += struct.pack('<BI', 2, read_qwc)
            output += b'\x03' + private + bytes((1, field))
    # Explicitly labelled diagnostic reads follow the original guest input.
    # They observe canonical memory after feedback without drawing or advancing
    # another field. Save their separate input beside the original GIF stream.
    for read in observation_reads:
        diagnostic = pcsx2_read_packet(read)
        output += struct.pack('<BBI', 0, 3, len(diagnostic)) + diagnostic
        output += struct.pack('<BI', 2, read['bytes'] // 16)
    path.write_bytes(output)


def pcsx2_read_packet(read):
    require(read['base'] % 256 == 0 and 0 <= read['base'] < 4194304 and
            read['pitch'] % 64 == 0 and 0 < read['pitch'] <= 2048 and
            0 < read['width'] <= 2048 and 0 < read['height'] <= 2048 and
            read['psm'] in (0, 2, 0x30), 'Invalid controlled diagnostic read')
    size = read['width'] * read['height'] * (2 if read['psm'] == 2 else 4)
    require(read['bytes'] == size and size % 16 == 0, 'Invalid diagnostic read size')
    writes = ((read['base'] // 256 | (read['pitch'] // 64 << 16) | read['psm'] << 24, 0x50),
              (0, 0x51), (read['width'] | read['height'] << 32, 0x52), (1, 0x53))
    return struct.pack('<QQ', 4 | 1 << 15 | 1 << 60, 14) + b''.join(
        struct.pack('<QQ', value, reg) for value, reg in writes)


def read_png(path):
    data = Path(path).read_bytes()
    require(data.startswith(b'\x89PNG\r\n\x1a\n'), "Expected PNG output")
    width, height, depth, color, compression, filtering, interlace = struct.unpack('>IIBBBBB', data[16:29])
    require(0 < width <= 4096 and 0 < height <= 4096 and depth == 8 and color in (0, 2, 6)
            and (compression, filtering, interlace) == (0, 0, 0), "Unsupported reference PNG")
    bpp = {0: 1, 2: 3, 6: 4}[color]
    compressed, at = bytearray(), 8
    while at < len(data):
        size = struct.unpack_from('>I', data, at)[0]
        require(at + size + 12 <= len(data), "Truncated PNG")
        if data[at + 4:at + 8] == b'IDAT':
            compressed += data[at + 8:at + 8 + size]
        at += size + 12
    raw = zlib.decompress(compressed)
    stride = width * bpp
    require(len(raw) == height * (stride + 1), "Invalid PNG row size")
    previous, pixels = bytearray(stride), bytearray()
    for y in range(height):
        offset = y * (stride + 1)
        mode, row = raw[offset], bytearray(raw[offset + 1:offset + stride + 1])
        require(mode <= 4, "Invalid PNG filter")
        for x in range(stride):
            a, b, c = row[x - bpp] if x >= bpp else 0, previous[x], previous[x - bpp] if x >= bpp else 0
            p = a + b - c
            distances = (abs(p - a), abs(p - b), abs(p - c))
            paeth = (a, b, c)[distances.index(min(distances))]
            row[x] = (row[x] + (0, a, b, (a + b) // 2, paeth)[mode]) & 255
        for x in range(width):
            pixels += bytes([row[x]]) * 3 if color == 0 else row[x * bpp:x * bpp + 3]
            pixels.append(row[x * bpp + 3] if bpp == 4 else 255)
        previous = row
    return width, height, pixels


def reference_environment(root):
    root = Path(root).resolve()
    env = dict(os.environ)
    for variable, name in (('XDG_CONFIG_HOME', 'config'), ('XDG_CACHE_HOME', 'cache'), ('XDG_DATA_HOME', 'data')):
        directory = root / name
        directory.mkdir(parents=True, exist_ok=True)
        env[variable] = str(directory)
    env['MESA_SHADER_CACHE_DIR'] = str(root / 'cache/mesa')
    env.pop('DISPLAY', None); env.pop('WAYLAND_DISPLAY', None)
    return env


def benchmark(args):
    """Five manual equal-input samples; never called by the regression runner."""
    binary = args.gs_tests.resolve(strict=True)
    root = args.output_dir.resolve(); root.mkdir(parents=True, exist_ok=True)
    require(not (root / 'report.json').exists(), 'Use a new benchmark directory')
    env = reference_environment(root / 'state')
    report = {'binary_sha256': hashlib.sha256(binary.read_bytes()).hexdigest(),
              'tool_sha256': hashlib.sha256(Path(__file__).read_bytes()).hexdigest(),
              'samples_per_workload': 5, 'workloads': {}}
    (root / 'tool-source.txt').write_bytes(Path(__file__).read_bytes())
    workloads = [(name, name, binary) for name in
                 ('warm_direct', 'cold_indexed', 'warm_indexed', 'palette_changes', 'gpu_aliases', 'pixel_controls', 'pipeline_controls', 'local_copies', 'guest_fifo', 'point_primitives', 'line_primitives', 'aa_triangles', 'cold_mips', 'warm_mips', 'mip_aliases', 'display_merge', 'display_feedback')]
    if args.baseline_gs_tests:
        baseline = args.baseline_gs_tests.resolve(strict=True)
        report['baseline_binary_sha256'] = hashlib.sha256(baseline.read_bytes()).hexdigest()
        workloads = [item for label, workload, current in workloads
                     for item in ((f'baseline_{label}', workload, baseline), (label, workload, current))]
    for label, workload, executable in workloads:
        samples = []
        for n in range(5):
            with (root / f'{label}-{n}.txt').open('wb') as log:
                process = subprocess.Popen([str(executable), '--no-colors', '--test-case=GS manual throughput'],
                                           cwd=root, env=dict(env, REEMOTION_TEST_GS_BENCHMARK=workload),
                                           stdout=log, stderr=subprocess.STDOUT)
                _, status, usage = os.wait4(process.pid, 0)
                process.returncode = os.waitstatus_to_exitcode(status)
            require(process.returncode == 0, f'{label} failed; inspect sample {n}')
            output = (root / f'{label}-{n}.txt').read_text()
            matches = re.findall(r'^GS_BENCHMARK (.+)$', output, re.MULTILINE)
            require(len(matches) == 1, 'Missing benchmark counters')
            sample = json.loads(matches[0]); sample['peak_rss_kib'] = usage.ru_maxrss
            samples.append(sample)
        report['workloads'][label] = {'samples': samples,
            'median_elapsed_ns': statistics.median(s['elapsed_ns'] for s in samples),
            'median_peak_rss_kib': statistics.median(s['peak_rss_kib'] for s in samples)}
        (root / 'report.json').write_text(json.dumps(report, indent=2) + '\n')
        print(label, report['workloads'][label]['median_elapsed_ns'], 'ns', flush=True)
    report['passed'] = True
    (root / 'report.json').write_text(json.dumps(report, indent=2) + '\n')


def pcsx2_software_command(command, root):
    if '-renderer' not in command or command[command.index('-renderer') + 1] != 'sw':
        return command
    # The fixed runner's -swthreads writes SWExtraThreads, but GSOptions reads
    # extrathreads. Use its existing -ini loader, without changing PCSX2 source.
    override = Path(root).resolve() / 'software-thread-override.ini'
    override.write_text('[EmuCore/GS]\nextrathreads = 0\n')
    if str(override) not in command:
        command = command[:-1] + ['-ini', str(override)] + command[-1:]
    return command


def pcsx2_software_config(root):
    config = json.loads((Path(root) / 'renderer-config.json').read_text())
    require(config['software_threads'] and all(n == 0 for n in config['software_threads']),
            'PCSX2 did not construct the explicitly selected single-thread software renderer')
    return config


def pcsx2_self_test(args):
    root = args.output_dir.resolve()
    root.mkdir(parents=True, exist_ok=True)
    writes = [(1 << 16, 0x4c), (1 << 32, 0x4e), (0x30000, 0x47),
              (63 << 16 | 63 << 48, 0x40), (0, 0x18), (6, 0),
              (0x3f800000800000ff, 1), (0, 5), (1024 | 1024 << 16, 5)]
    stream = struct.pack('<QQ', len(writes) | 1 << 15 | 1 << 60, 14)
    stream += b''.join(struct.pack('<QQ', value, register) for value, register in writes)
    dump = root / 'red-sprite.gs'
    pcsx2_dump(dump, stream)
    command = [str(args.pcsx2_gsrunner.resolve()), '-surfaceless', '-renderer', 'sw', '-swthreads', '0',
               '-loop', '1', '-dump', 'rt', '-dump', 'z', '-dump', 'a',
               '-dumpdir', str(root / 'images'), '-logfile', str(root / 'emulog.txt'), str(dump)]
    command = pcsx2_software_command(command, root)
    env = reference_environment(root)
    pcsx2_fifo_capture(command, root, env, expected_captures=0)
    images = list((root / 'images').rglob('*.png'))
    require(images, "PCSX2 produced no image")
    matches = 0
    for image in images:
        width, height, pixels = read_png(image)
        if width == height == 64 and all(pixels[i:i + 3] == b'\xff\x00\x00' for i in range(0, len(pixels), 4)):
            matches += 1
    require(matches, "PCSX2 red sprite pixels differ from literal red")
    # Nonzero initial VRAM must survive the exact version9 Freeze layout.
    # Zero-only state cannot detect a misplaced obsolete GIFReg field.
    initial = root / 'initial-vram'; initial.mkdir(exist_ok=True)
    page = b''.join(struct.pack('<I', 0xa5000000 | n) for n in range(2048))
    initial_ram = page * 512
    reads = [(1 << 16, 0x50), (0, 0x51), (16 | (6 << 32), 0x52), (1, 0x53)]
    read_stream = struct.pack('<QQ', 4 | (1 << 15) | (1 << 60), 14)
    read_stream += b''.join(struct.pack('<QQ', value, reg) for value, reg in reads)
    read_dump = initial / 'initial-vram.gs'
    pcsx2_dump(read_dump, read_stream, initial_vram=initial_ram, read_qwc=24)
    (initial / 'initial-vram.bin').write_bytes(initial_ram)
    (initial / 'input.gif').write_bytes(read_stream)
    read_command = [str(args.pcsx2_gsrunner.resolve()), '-surfaceless', '-renderer', 'sw',
                    '-swthreads', '0', '-loop', '1', '-logfile', str(initial / 'emulog.txt'), str(read_dump)]
    captures = pcsx2_fifo_capture(read_command, initial, env)
    expected_read = b''.join(struct.pack('<I', 0xa5000000 | (pixel_offset(x, y) // 4))
                             for y in range(6) for x in range(16))
    require(all(c == expected_read for c in captures), 'PCSX2 explicit initial VRAM bytes differ')
    (initial / 'expected.fifo.bin').write_bytes(expected_read)
    # -dump exports read-circuit sources and disables final snapshots. A
    # separate equal-input replay, without -dump, observes the merged output.
    merged = root / 'merge'; merged.mkdir(exist_ok=True)
    merge_ram = bytearray(4194304)
    for base, color in ((0x200000, 0x400000ff), (0x300000, 0x80ff0000)):
        merge_ram[base:base + 8192] = struct.pack('<I', color) * 2048
    display = 640 | (25 << 12) | (3 << 23) | (255 << 32) | (31 << 44)
    registers = {0: 3 | 32 | (128 << 8), 0x10: 2 << 13, 0x20: 0,
                 0x70: (0x200000 // 8192) | (1 << 9), 0x80: display,
                 0x90: (0x300000 // 8192) | (1 << 9), 0xa0: display}
    merge_dump = merged / 'merge.gs'
    pcsx2_dump(merge_dump, stream, initial_vram=merge_ram, private_registers=registers,
               field_sequence=(0, 0, 0, 0))
    (merged / 'initial-vram.bin').write_bytes(merge_ram)
    (merged / 'private-registers.json').write_text(json.dumps(registers, indent=2) + '\n')
    settings = merged / 'reference.ini'
    settings.write_text('[EmuCore/GS]\nScreenshotSize = 2\nlinear_present_mode = 0\n'
                        'deinterlace_mode = 2\npcrtc_antiblur = false\npcrtc_offsets = false\n')
    merge_command = [str(args.pcsx2_gsrunner.resolve()), '-surfaceless', '-renderer', 'sw',
                     '-swthreads', '0', '-loop', '1', '-ini', str(settings),
                     '-dumpdir', str(merged / 'images'), '-logfile', str(merged / 'emulog.txt'), str(merge_dump)]
    pcsx2_fifo_capture(merge_command, merged, env, expected_captures=0)
    merge_images = sorted((merged / 'images').glob('*_frame*.png'))
    require(merge_images, 'PCSX2 produced no final merge snapshot')
    for image in merge_images:
        w, h, pixels = read_png(image)
        require((w, h) == (64, 32) and all(pixels[n:n + 3] == b'\x80\x00\x7f'
                                         for n in range(0, len(pixels), 4)),
                'PCSX2 final merge differs from literal red128 blue127')
    (root / 'report.json').write_text(json.dumps({'passed': True, 'pcsx2_revision': PCSX2_REVISION,
                                                 'renderer_configurations': {name: pcsx2_software_config(directory) for name, directory in (('red', root), ('initial_vram', initial), ('merge', merged))},
                                                 'matching_images': matches, 'pixels': 4096,
                                                 'initial_vram_captures': len(captures), 'initial_vram_bytes_each': 384,
                                                 'merge_images': len(merge_images), 'merge_extent': [64, 32],
                                                 'binary_sha256': hashlib.sha256(args.pcsx2_gsrunner.read_bytes()).hexdigest(),
                                                 'tool_sha256': hashlib.sha256(Path(__file__).read_bytes()).hexdigest()}, indent=2) + '\n')
    (root / 'tool-source.txt').write_bytes(Path(__file__).read_bytes())
    print('PASS PCSX2 software GS: literal red, four complete initial-VRAM FIFO captures and final dual merge')


def suite_cases():
    source = Path(__file__).resolve().parents[1] / 'tests/homebrew/homebrew-gs/cases.def'
    pattern = r'GS_CASE\((\w+),\s*(\w+),\s*(0x[0-9a-f]+),\s*(0x[0-9a-f]+),\s*(0x[0-9a-f]+)\)'
    cases = [{'name': name, 'kind': kind, 'psm': int(psm, 16),
              'color': int(color, 16), 'z': int(z, 16),
              'color_psm': 2 if kind == 'Rgb16' else 1 if kind == 'Rgb24' else 0}
             for name, kind, psm, color, z in re.findall(pattern, source.read_text())]
    clut_pattern = r'GS_CLUT_CASE\((\w+),\s*(0x[0-9a-f]+),\s*(0x[0-9a-f]+),\s*(\d+),\s*(\d+),\s*(\w+),\s*(0x[0-9a-f]+),\s*(0x[0-9a-f]+)\)'
    cluts = [{'name': name, 'kind': 'Clut', 'psm': 0x30, 'color_psm': 0,
              'index_psm': int(psm, 16), 'cpsm': int(cpsm, 16), 'csm': int(csm),
              'csa': int(csa), 'scenario': scenario, 'color': int(color, 16), 'z': int(z, 16)}
             for name, psm, cpsm, csm, csa, scenario, color, z in re.findall(
                 clut_pattern, source.with_name('clut_cases.def').read_text())]
    require(cases[-1]['name'] == 'restore_red', 'Missing final scanout restoration')
    pixel_pattern = r'GS_PIXEL_CASE\((\w+),\s*(0x[0-9a-f]+),\s*(0x[0-9a-f]+),\s*(0x[0-9a-f]+),\s*(0x[0-9a-f]+),\s*(\d+),\s*(0x[0-9a-f]+),\s*(\w+),\s*(0x[0-9a-f]+),\s*(0x[0-9a-f]+)\)'
    pixels = [{'name': name, 'kind': 'Pixel', 'psm': 0x30, 'color_psm': int(psm, 16),
               'initial': int(initial, 16), 'source': int(src, 16), 'test': int(test, 16),
               'flags': int(flags), 'mask': int(mask, 16), 'scenario': scenario,
               'color': int(color, 16), 'z': int(z, 16)}
              for name, psm, initial, src, test, flags, mask, scenario, color, z in re.findall(
                  pixel_pattern, source.with_name('pixel_cases.def').read_text())]
    pipeline_pattern = r'GS_PIPELINE_CASE\((\w+),\s*(0x[0-9a-f]+),\s*(\w+),\s*(0x[0-9a-f]+),\s*(0x[0-9a-f]+)\)'
    pipeline = [{'name': name, 'kind': 'Pipeline', 'psm': 0x30, 'color_psm': int(psm, 16),
                 'scenario': scenario, 'color': int(color, 16), 'z': int(z, 16)}
                for name, psm, scenario, color, z in re.findall(
                    pipeline_pattern, source.with_name('pipeline_cases.def').read_text())]
    memory_pattern = r'GS_MEMORY_CASE\((\w+),\s*(0x[0-9a-f]+),\s*(0x[0-9a-f]+),\s*(\w+),\s*(0x[0-9a-f]+),\s*(0x[0-9a-f]+)\)'
    memory = [{'name': name, 'kind': 'Memory', 'psm': 0x30, 'color_psm': int(frame, 16),
               'texture_psm': int(texture, 16), 'scenario': scenario, 'color': int(color, 16), 'z': int(z, 16)}
              for name, frame, texture, scenario, color, z in re.findall(
                  memory_pattern, source.with_name('memory_cases.def').read_text())]
    transfer_pattern = r'GS_TRANSFER_CASE\((\w+),\s*(0x[0-9a-f]+),\s*(0x[0-9a-f]+),\s*(\w+),\s*(0x[0-9a-f]+),\s*(0x[0-9a-f]+)\)'
    transfers = [{'name': name, 'kind': 'Transfer', 'psm': 0x30, 'color_psm': 0,
                  'source_psm': int(src, 16), 'target_psm': int(dst, 16),
                  'scenario': scenario, 'color': int(color, 16), 'z': int(z, 16)}
                 for name, src, dst, scenario, color, z in re.findall(
                     transfer_pattern, source.with_name('transfer_cases.def').read_text())]
    primitive_pattern = r'GS_PRIMITIVE_CASE\((\w+),\s*(\w+),\s*(0x[0-9a-f]+),\s*(0x[0-9a-f]+)\)'
    primitives = [{'name': name, 'kind': 'Primitive', 'psm': 0x30, 'color_psm': 0,
                   'scenario': scenario, 'color': int(color, 16), 'z': int(z, 16)}
                  for name, scenario, color, z in re.findall(
                      primitive_pattern, source.with_name('primitive_cases.def').read_text())]
    mip_pattern = r'GS_MIP_CASE\((\w+),\s*(0x[0-9a-f]+),\s*(\w+),\s*(0x[0-9a-f]+),\s*(0x[0-9a-f]+),\s*(0x[0-9a-f]+)\)'
    mips = [{'name': name, 'kind': 'Mip', 'psm': 0x30, 'color_psm': 0,
             'texture_psm': int(psm, 16), 'scenario': scenario, 'arg': int(arg, 16),
             'color': int(color, 16), 'z': int(z, 16)}
            for name, psm, scenario, arg, color, z in re.findall(
                mip_pattern, source.with_name('mip_cases.def').read_text())]
    scan_pattern = r'GS_SCAN_CASE\((\w+),\s*(\w+),\s*(0x[0-9a-f]+),\s*(0x[0-9a-f]+),\s*(0x[0-9a-f]+)\)'
    scans = [{'name': name, 'kind': 'Scan', 'psm': 0x30, 'color_psm': 0, 'source_psm': 0,
              'scenario': scenario, 'arg': int(arg, 16), 'color': int(color, 16), 'z': int(z, 16)}
             for name, scenario, arg, color, z in re.findall(
                 scan_pattern, source.with_name('scan_cases.def').read_text())]
    raster_pattern = r'GS_RASTER_CASE\((\w+),\s*(0x[0-9a-f]+),\s*(0x[0-9a-f]+),\s*(\w+),\s*(\d+),\s*(0x[0-9a-f]+),\s*(0x[0-9a-f]+)\)'
    rasters = [{'name': name, 'kind': 'Raster', 'psm': int(depth, 16), 'color_psm': int(frame, 16),
                'scenario': scenario, 'arg': int(arg), 'color': int(first, 16), 'z': int(second, 16)}
               for name, frame, depth, scenario, arg, first, second in re.findall(
                   raster_pattern, source.with_name('raster_cases.def').read_text())]
    boundary_pattern = r'GS_BOUNDARY_CASE\((\w+),\s*(\w+),\s*(0x[0-9a-f]+),\s*(0x[0-9a-f]+)\)'
    boundaries = [{'name': name, 'kind': 'Boundary', 'psm': 0x30, 'color_psm': 0,
                   'scenario': scenario, 'arg': int(arg, 16), 'color': int(color, 16), 'z': 20}
                  for name, scenario, arg, color in re.findall(
                      boundary_pattern, source.with_name('boundary_cases.def').read_text())]
    return cases[:-1] + cluts + pixels + pipeline + memory + transfers + primitives + mips + scans + rasters + boundaries + cases[-1:]


def reference_address(psm, base, x, y):
    """Independent bit-address calculation, never calls the product swizzler."""
    half = psm in (2, 10, 0x32, 0x3a)
    page = x // 64 + y // (64 if half else 32)
    if half:
        bx, by = x // 16 % 4, y // 8 % 8
        block = ((bx & 1) << 1) | (by & 1)
        block |= (((by & 2) << 2) | (by & 4) | ((bx & 2) << 3)) if psm in (10, 0x3a) else (((by & 2) << 1) | ((bx & 2) << 2) | ((by & 4) << 2))
        element = (((x & 1) << 1) | ((x & 6) << 2) | ((x & 8) >> 3) | ((y & 1) << 2)) * 2
    else:
        bx, by = x // 8 % 8, y // 8 % 4
        block = (bx & 1) | ((by & 1) << 1) | ((bx & 2) << 1) | ((by & 2) << 2) | ((bx & 4) << 2)
        element = ((x & 1) | ((y & 1) << 1) | ((x & 6) << 1)) * 4
    address = base + page * 8192 + block * 256 + (y // 2 % 4) * 64 + element
    return (address ^ (0x1800 if psm >= 0x30 else 0)) & 0x3fffff


def primitive_expected(scenario, x, y):
    """Literal small coverage/attribute oracles, independent of the renderer."""
    if x >= 8 or y >= 8:
        return 0, 10
    high = False
    color = 0
    if scenario in ('Points', 'AaPoint'):
        color = 0x80000080 if (x, y) in ((1, 1), (3, 2), (3, 4), (5, 5)) else 0
        high = True
    elif re.fullmatch(r'Line[0-7]', scenario):
        pixels = (((1,1),(2,2),(3,2),(4,3)), ((5,3),(4,3),(3,2),(2,2)),
                  ((1,1),(2,2),(2,3),(3,4)), ((3,5),(3,4),(2,3),(2,2)),
                  ((1,5),(2,5),(3,4),(4,4)), ((5,3),(4,4),(3,4),(2,5)),
                  ((5,1),(5,2),(4,3),(4,4)), ((3,5),(4,4),(4,3),(5,2)))
        color = 0x80402010 if (x, y) in pixels[int(scenario[-1])] else 0
        high = True
    elif scenario == 'Fraction':
        color = 0x80402010 if (x, y) in ((2,2),(3,2),(4,3),(5,3)) else 0
    elif scenario == 'Zero':
        pass
    elif scenario == 'Strip':
        color = 0x80000080 if y == 1 and 1 <= x <= 4 else 0x80800000 if y == 5 and 2 <= x <= 5 else 0
    elif scenario == 'Packed':
        color = 0x80000080 if (x, y) == (2, 3) else 0
        high = True
    elif scenario in ('Triangle', 'TriangleReverse'):
        color = 0x80000080 if x >= 1 and y >= 1 and x + y < 7 else 0
    elif scenario in ('AaTriangle', 'AaTriangleReverse'):
        color = (0x7f00007f if x + y == 7 else 0x80000080) if x >= 1 and y >= 1 and x + y <= 7 else 0
    elif scenario == 'Shared':
        color = 0x40000040 if 1 <= x < 5 and 1 <= y < 5 else 0
    elif scenario in ('Sprite', 'AaSprite'):
        color = 0x80000080 if 2 <= x <= 5 and 2 <= y <= 5 else 0
    elif scenario in ('AaLine', 'AaAbe', 'AaAlpha', 'AaPabe', 'AaTest', 'AaZbOnly'):
        if 1 <= x <= 4:
            if scenario in ('AaTest', 'AaZbOnly'):
                color = 0x60000060 if y == 1 else 0
            elif scenario == 'AaAlpha':
                color = 0x40000040 if y in (1, 2) else 0
            elif scenario == 'AaPabe':
                color = 0x60000080 if y == 1 else 0x1f000080 if y == 2 else 0
            else:
                color = 0x60000060 if y == 1 else 0x1f00001f if y == 2 else 0
        return color, 10
    elif scenario == 'Clip':
        color = 0x80000080 if 1 <= x <= 3 and y == 3 else 0
    elif scenario in ('Uv', 'Stq'):
        colors = (0x800000ff,0x8000ff00,0x80ff0000,0x8000ffff,0x80ff00ff,0x80ffff00,0x80808080,0x80ffffff)
        color = colors[(0,0,1,2,2,3,3,3)[x] if scenario == 'Stq' else x] if y == 1 else 0
    elif 1 <= x <= 4 and y == 1:
        color = ((0x80000000,0x80202020,0x80404040,0x80606060)[x-1] if scenario == 'Gouraud' else
                 (0x80000000,0x80000010,0x80000020,0x80000030)[x-1] if scenario == 'Fog' else
                 0x80808080 if scenario == 'Flat' else 0x80000080)
    depth = 0xfedcba98 if color and high else 20 if color else 10
    if scenario == 'Strip' and color and y == 5:
        depth = 30
    if scenario == 'Z' and color:
        depth = (8,10,12,14)[x-1]
    if scenario in ('AaTriangle', 'AaTriangleReverse') and x + y == 7:
        depth = 10
    return color, depth


SCAN_COLORS = (0x800000ff,0x8000ff00,0x80ff0000,0x8000ffff,
               0x80ff00ff,0x80ffff00,0x80808080,0x80ffffff)


def scan_expected(case, x, y):
    k, arg = case['scenario'], case['arg']
    if k == 'Format' and arg == 0x12: return 0x80664422 if x & 1 else 0x80aa5511
    if k == 'Field': return SCAN_COLORS[y & 7]
    if k == 'Frame': return SCAN_COLORS[(y // 2) & 7]
    if k == 'FieldToFrame': return SCAN_COLORS[(y * 2) & 7] if y < 32 else 0x80112233
    if k == 'History': return 0x800000ff if y == 1 else 0x80ff0000
    if k == 'ModeHistory': return 0x800000ff if y in (1, 3) else 0x80ff0000
    if k == 'Subpixel': return 0x8000ff00 if x < 2 else 0x80ff0000
    if k == 'Sample': return (0x80ff0000,0x80ff00ff,0x80808080,0x800000ff)[(x+y)&3] if x < 32 and y < 32 else 0x0000ff00
    if k == 'WrapDest': return 0x80112233 if x >= 56 and y >= 56 else 0x8000ffff
    if k == 'ZeroPitch': return 0x80ff0000 if y < 32 else 0x80112233
    if k == 'UploadAlias': return 0x8000ff00 if y == 0 and x < 8 else 0x800000ff
    if k == 'HMag': return 0x8000ff00 if x < 2 else SCAN_COLORS[((x-2)//2)&7]
    if k == 'VMag': return 0x8000ff00 if y < 2 else SCAN_COLORS[((y-2)//2)&7]
    return case['color']


def scan_image_extent(case):
    k, arg = case['scenario'], case['arg']
    if k == 'Enable' and arg == 0: return 640, 224
    if k == 'BgPal': return 640, 512
    return (130 if k == 'HMag' else 65 if k == 'Subpixel' else 64,
            130 if k == 'VMag' else 64)


def scan_image_expected(case, x, y):
    k = case['scenario']
    if k in ('Convert', 'Out2'): color = 0xc08040
    elif k == 'FieldToFrame': color = SCAN_COLORS[y & 7]
    elif k == 'ModeHistory': color = 0x00ff00 if not y & 1 else 0x0000ff if y <= 3 else 0xff0000
    elif k == 'Subpixel': color = 0xff0000 if x < 64 else 0x00ff00
    elif k == 'Sample': color = SCAN_COLORS[(x+y)&7]
    elif k == 'WrapDest': color = 0x00ffff
    elif k == 'ZeroPitch': color = 0x0000ff if y < 32 else 0xff0000
    elif k == 'Overlap': color = SCAN_COLORS[x&7]
    elif k in ('RenderAlias', 'UploadAlias'): color = 0x0000ff
    elif k == 'Stop': color = 0xff0000 if y < 2 else 0x0000ff
    elif k == 'HMag': color = 0x00ff00 if x < 2 else SCAN_COLORS[((x-2)//2)&7]
    elif k == 'VMag': color = 0x00ff00 if y < 2 else SCAN_COLORS[((y-2)//2)&7]
    else: color = scan_expected(case, x, y)
    return color | 0xff000000


def scan_fifo_word(case, word):
    k = case['scenario']
    if k == 'WrapDest': return 0x8000ffff
    if k == 'Overlap': return SCAN_COLORS[max(word % 16 - 1, 0) & 7]
    return scan_expected(case, word % 16, word // 16)


def scan_alias_observation(case, ram):
    k = case['scenario']
    if k not in ('WrapDest', 'Overlap', 'ZeroPitch'):
        return None
    mismatches, first = 0, []
    base = 0x3fff00 if k == 'WrapDest' else 0x200000 if k == 'Overlap' else 0
    for y in range(64):
        for x in range(64):
            address = reference_address(0, base, x, y % 32 if k == 'ZeroPitch' else y)
            actual = struct.unpack_from('<I', ram, address)[0]
            expected = (0x8000ffff if k == 'WrapDest' else 0x80ff0000 if k == 'ZeroPitch' else
                        SCAN_COLORS[max(x - 1, 0) & 7])
            if actual != expected:
                mismatches += 1
                if len(first) < 8:
                    first.append(dict(x=x, y=y, address=hex(address), actual=hex(actual), expected=hex(expected)))
    return dict(passed=not mismatches, verified_pixels=4096, mismatched_pixels=mismatches,
                first_mismatches=first)


def raster_color(case, x, y):
    if case['scenario'] == 'Repeat':
        page_height = 64 if case['color_psm'] in (2, 10) else 32
        return case['z'] if y // page_height == 1 else case['color']
    height = 64 if case['color_psm'] == 2 else 32
    return ((0xab00000a if case['color_psm'] == 1 else 10) if y >= height else
            case['color'] if y < height // 2 else case['z'])


def raster_alias_observation(case, color):
    if case['kind'] != 'Raster' or case['scenario'] != 'Repeat':
        return None
    page_height = 64 if case['color_psm'] in (2, 10) else 32
    mismatches, first = 0, []
    for y in range(page_height, page_height * 3):
        for x in range(64):
            actual, expected = color(x, y), raster_color(case, x, y)
            if actual != expected:
                mismatches += 1
                if len(first) < 8:
                    first.append(dict(x=x, y=y, actual=hex(actual), expected=hex(expected)))
    return dict(passed=not mismatches, verified_pixels=page_height * 128,
                mismatched_pixels=mismatches, first_mismatches=first)


def expected_suite_pixel(case, x, y=0):
    color, depth = case['color'], case['z']
    if case['kind'] == 'Boundary':
        return (0x80000606 if case['scenario'] == 'Context' and x >= 32 else color), depth
    if case['kind'] == 'Raster':
        depth = (10 if case['scenario'] == 'Repeat' else
                 raster_color(case, x ^ 32, y ^ (32 if case['psm'] == 0x32 else 16)))
        return raster_color(case, x, y), depth
    if case['kind'] == 'Scan':
        return scan_expected(case, x, y), depth
    if case['kind'] == 'Mip':
        scenario = case['scenario']
        if scenario == 'Line' and y != 8 or scenario == 'Point' and (x,y) != (8,8):
            return 0, 10
        if scenario in ('Triangle', 'Strip', 'Fan', 'Line'):
            color = 0x800000ff if x < 38 else 0x8000ff00
        if scenario == 'Context' and x >= 32:
            color = 0x80402010
        if scenario == 'Dirty' and x >= 32:
            color = 0x80ff0000
        return color, depth
    if case['kind'] == 'Primitive':
        return primitive_expected(case['scenario'], x, y)
    if case['kind'] == 'Memory' and case['scenario'] == 'Grid' and x < 32 and y < 32:
        color = 0x801f
    if case['kind'] in ('TriangleQ', 'StripQ', 'FanQ'):
        color = (0x800000ff, 0x8000ff00, 0x80ff0000, 0x8000ffff)[x // 16]
    if case['kind'] == 'Transfer' and case['scenario'].startswith('Overlap'):
        normal = ('01234567' '10123456' '21234567' '32345670'
                  '43456701' '54567012' '65670123' '76701234')
        propagated = ('01234567' '10123456' '21012345' '32101234'
                      '43210123' '54321012' '65432101' '76543210')
        indices = propagated if case['scenario'] == 'Overlap2' else normal
        color = (0x800000ff, 0x8000ff00, 0x80ff0000, 0x8000ffff,
                 0x80ff00ff, 0x80ffff00, 0x80808080, 0x80ffffff)[int(indices[(y // 8) * 8 + x // 8])]
    if case['kind'] == 'TriangleZ':
        depth = 8 + x // 8
    if case['kind'] == 'Pipeline':
        scenario = case['scenario']
        if scenario.startswith('Scan'):
            masked = y % 2 == (1 if scenario == 'ScanOdd' else 0)
            color = 0x80112233 if masked or scenario == 'ScanDate' else 0xc0446688 if scenario == 'ScanFba' else 0x40446688
            depth = 10 if masked or scenario == 'ScanDate' else 20
        if scenario == 'FogTriangle':
            ramp = (0x80000000,0x80010101,0x80020202,0x80030303,0x80040404,0x80050505,0x80060606,0x80070707,
                    0x80080808,0x80090909,0x800a0a0a,0x800b0b0b,0x800c0c0c,0x800d0d0d,0x800e0e0e,0x800f0f0f,
                    0x80101010,0x80111111,0x80121212,0x80131313,0x80141414,0x80151515,0x80161616,0x80171717,
                    0x80181818,0x80191919,0x801a1a1a,0x801b1b1b,0x801c1c1c,0x801d1d1d,0x801e1e1e,0x801f1f1f)
            color = ramp[x // 2]
        grids = {
            'DitherTriangle': (0xbdef,0xbdef,0xbdef,0xc1ef,0xc1ef,0xc1f0,0xc210,0xc210,0xc210,0xc210,0xc1f0,0xc1ef,0xc1ef,0xbdef,0xbdef,0xbdef),
            'WrapLowTriangle': (0xffff,0xffff,0xffff,0x8000,0x8000,0x8000,0x8000,0x8000,0x8000,0x8000,0x8000,0x8000,0x8000,0xffff,0xffff,0xffff),
            'WrapHighTriangle': (0xffff,0xffff,0xffff,0xffff,0xffff,0xffff,0x8000,0x8000,0x8000,0x8000,0xffff,0xffff,0xffff,0xffff,0xffff,0xffff),
        }
        if scenario in grids: color = grids[scenario][(y % 4) * 4 + x % 4]
    if case['kind'] == 'Clut':
        if case['scenario'] == 'DirtyLoad': color = 0x800000ff if x < 32 else 0x80ff0000
        if case['scenario'] == 'Grid':
            xs = '0123103223013210103201233210230123013210012310323210230110320123'
            ys = '3210230110320123230132100123103223013210012310323210230110320123'
            palettes = (
                (0x80ff5a00,0x80fe5b01,0x80f85d07,0x80f75208,0x80f0550f,0x80ef4a10,0x80e0451f,0x80df7a20,0x80c0653f,0x80bf1a40,0x8080257f,0x807fda80,0x8040e5bf,0x800faaf0,0x8001a4fe,0x8000a5ff),
                (0x80ff5a00,0x80fe5b01,0x80fd5802,0x80fc5903,0x80fb5e04,0x80fa5f05,0x80f95c06,0x80f85d07,0x80f75208,0x80f65309,0x80f5500a,0x80f4510b,0x80f3560c,0x80f2570d,0x80f1540e,0x80f0550f),
                (0x80000000,0x80080008,0x80380038,0x80000840,0x80380878,0x80001080,0x803818f8,0x80002000,0x803838f8,0x80404000,0x807878f8,0x80808000,0x80b8b8f8,0x80c0f080,0x80f0f8f0,0x80f8f8f8),
                (0x80000000,0x80080008,0x80100010,0x80180018,0x80200020,0x80280028,0x80300030,0x80380038,0x80000840,0x80080848,0x80100850,0x80180858,0x80200860,0x80280868,0x80300870,0x80380878))
            palette = (0 if case['cpsm'] == 0 else 2) + (0 if case['index_psm'] in (0x13,0x1b) else 1)
            color = palettes[palette][int(xs[x]) + int(ys[y]) * 4]
    return color, depth


def compare_suite(case, pixel, color_mask=0xffffffff, depth_mask=0xffffffff):
    errors, first, samples = [0, 0], [], []
    for y in range(64):
        for x in range(64):
            actual = pixel(x, y)
            expected = expected_suite_pixel(case, x, y)
            mismatch = ((actual[0] ^ expected[0]) & color_mask,
                        (actual[1] ^ expected[1]) & depth_mask)
            if ((y == 8 and x in (8, 24, 40, 56)) or
                    (case['kind'] == 'Primitive' and
                     (x, y) in ((1,1), (2,1), (3,2), (4,3), (6,1), (3,4), (5,5)))):
                samples.append({'x': x, 'y': y, 'actual': [hex(v) for v in actual],
                                'expected': [hex(v) for v in expected]})
            for n in range(2):
                errors[n] += bool(mismatch[n])
            if any(mismatch) and len(first) < 8:
                first.append({'x': x, 'y': y, 'actual': [hex(v) for v in actual],
                              'expected': [hex(v) for v in expected]})
    return {'passed': not any(errors), 'color_mismatches': errors[0], 'depth_mismatches': errors[1],
            'verified_pixels': 4096, 'color_mask': hex(color_mask), 'depth_mask': hex(depth_mask),
            'first_mismatches': first, 'literal_samples': samples}


def ram_pixel(case, ram, x, y):
    cbytes = 2 if case['color_psm'] in (2, 10, 0x32, 0x3a) else 4
    zbytes = 2 if case['psm'] in (0x32, 0x3a) else 4
    c = reference_address(case['color_psm'], 0, x, y)
    z = reference_address(case['psm'], 0x100000, x, y)
    return int.from_bytes(ram[c:c + cbytes], 'little'), int.from_bytes(ram[z:z + zbytes], 'little')


def fifo_expected(case):
    if case['kind'] == 'Scan':
        return b''.join(struct.pack('<I', scan_fifo_word(case, w)) for w in range(96))
    if case['kind'] != 'Transfer' or case['scenario'] != 'Read':
        return None
    psm = case['source_psm']
    pattern = (bytes.fromhex('204080') if psm in (1, 0x31) else
               bytes.fromhex('04c1') if psm in (2, 10, 0x32, 0x3a) else
               bytes.fromhex('02') if psm in (0x13, 0x1b) else
               bytes.fromhex('22') if psm in (0x14, 0x24, 0x2c) else
               bytes.fromhex('204080c0'))
    return pattern * (384 // len(pattern))


def compare_fifo(case, data):
    expected = fifo_expected(case)
    require(expected is not None and len(data) == 384, 'Incomplete GS FIFO observation')
    mismatches = [i for i, (a, b) in enumerate(zip(data, expected)) if a != b]
    return {'passed': not mismatches, 'verified_bytes': len(data),
            'mismatched_bytes': len(mismatches), 'first_offsets': mismatches[:16],
            'literal_samples': [{'word': i, 'actual': hex(struct.unpack_from('<I', data, i * 4)[0]),
                                 'expected': hex(struct.unpack_from('<I', expected, i * 4)[0])}
                                for i in (0, 1, 2, 95)]}


def play_scan_display_difference(case, image, result):
    """Predict the inspected debugger reader, never replace the GS oracle."""
    if result['passed'] or result.get('documented_reference_difference'):
        return
    k, arg = case['scenario'], case['arg']
    if k not in ('Enable', 'SourceAlpha', 'Alpha', 'Controls', 'Frame', 'History',
                 'ModeHistory', 'Subpixel', 'HMag', 'VMag'):
        return
    width, height, pixels = read_png(image)
    extent = (64, 32 if k in ('Frame', 'ModeHistory') else 64)
    if (width, height) != extent:
        return
    def observed(x, y):
        if k == 'Enable': return 0xff0000ff if arg == 1 else 0xffff0000
        if k in ('SourceAlpha', 'Alpha', 'Controls'):
            alpha = min(128, arg if k != 'Controls' else 64)
            return 0xff000000 | (255 * alpha // 128) | (255 * (128 - alpha) // 128 << 16)
        if k == 'Frame': return SCAN_COLORS[y & 7] | 0xff000000
        if k in ('History', 'ModeHistory'): return 0xff0000ff if y < 2 else 0xffff0000
        # The zero-alpha top layer still forces output alpha to255, even over
        # an initially transparent uncovered pixel in ComposeScreenshot.
        if k == 'Subpixel': return 0xff000000 if x == 0 else 0xffff0000
        if k == 'HMag': return SCAN_COLORS[x & 7] | 0xff000000
        return SCAN_COLORS[y & 7] | 0xff000000
    if all(struct.unpack_from('<I', pixels, (y * width + x) * 4)[0] == observed(x, y)
           for y in range(height) for x in range(width)):
        result['documented_reference_difference'] = True
        result['difference_reason'] = 'play_debugger_composition_128_alpha_without_background_field_history_or_vck_grid'
        result['verified_observation_pixels'] = width * height


def play_scan_difference(case, ram, fifo, image, result):
    def root_color(x, y):
        if case['scenario'] == 'RenderAlias': return 0x40881119
        if case['scenario'] == 'UploadAlias' and y == 0 and x < 8: return 0x8000ff00
        # BeginTransfer rounds24 bytes up to32, and the Vulkan host uploader
        # processes floor(32/3)=10 pixels instead of the requested8. Both
        # extra pixels consume known zero GIF padding, preserving CT24 alpha.
        if case['scenario'] == 'UploadAlias' and y == 1 and x < 2: return 0x80000000
        return 0x80112233
    no_write = all(ram_pixel(case, ram, x, y) == (root_color(x, y), 10)
                   for y in range(64) for x in range(64))
    if case['scenario'] == 'Overlap':
        no_write &= all(struct.unpack_from('<I', ram, reference_address(0, 0x200000, x, y))[0] == SCAN_COLORS[x & 7]
                        for y in range(64) for x in range(64))
    if case['scenario'] == 'WrapDest':
        # That final physical block was not initialized by this case. Prove
        # its preservation against the actual immediately preceding snapshot;
        # never assign an invented value to retained GS memory.
        previous = image.parent.parent / 'scan_feedback_sampling' / 'play.ram.bin'
        no_write &= previous.exists() and previous.read_bytes()[-256:] == ram[-256:]
    base = 0x3fff00 if case['scenario'] == 'WrapDest' else 0x200000 if case['scenario'] == 'Overlap' else 0
    raw_read = b''.join(struct.pack('<I', struct.unpack_from('<I', ram, reference_address(0, base, x, y))[0])
                        for y in range(6) for x in range(16))
    fifo_matches_memory = fifo == raw_read
    stale_fifo = (case['scenario'] in ('RenderAlias', 'UploadAlias') and
                  fifo == struct.pack('<I', 0x80112233 if case['scenario'] == 'RenderAlias' else 0x40881119) * 96)
    play_scan_display_difference(case, image, result['display'])
    result['observed_canonical_feedback_write_absent'] = no_write
    result['fifo_matches_actual_canonical_memory'] = fifo_matches_memory
    result['recurring_fifo_matches_exact_previous_buffer'] = stale_fifo
    display_known = result['display']['passed'] or result['display'].get('documented_reference_difference', False)
    if not result['passed'] and no_write and (fifo_matches_memory or stale_fifo) and display_known:
        result['documented_reference_difference'] = True
        result['difference_reason'] = 'play_privileged_feedback_registers_and_completion_are_unimplemented'
        if stale_fifo and not fifo_matches_memory:
            result['difference_reason'] += ';play_recurring_local_read_skips_submission_and_wait_and_returns_previous_buffer'
        if case['scenario'] == 'UploadAlias':
            result['difference_reason'] += ';play_ct24_quadword_padding_writes_two_extra_pixels'
        if not result['display']['passed']:
            result['difference_reason'] += ';' + result['display']['difference_reason']


def play_case_observation(case, ram, fifo=None, display_image=None):
    result = compare_suite(case, lambda x, y: ram_pixel(case, ram, x, y))
    alias = raster_alias_observation(case, lambda x, y: ram_pixel(case, ram, x, y)[0])
    if alias is not None:
        result['alias_memory'] = alias
        result['passed'] &= alias['passed']
    color_passed = result['passed']
    color_reason = None if color_passed else play_difference(case, ram)
    fifo_reason, fifo_passed = None, True
    if fifo_expected(case) is not None:
        result['fifo'] = compare_fifo(case, fifo)
        fifo_passed = result['fifo']['passed']
        if (not fifo_passed and case['source_psm'] in (10, 0x32, 0x14, 0x24, 0x2c)
                and fifo == struct.pack('<96I', *([0xdeadbeef] * 96))):
            fifo_reason = 'play_transfer_read_handler_is_unimplemented_for_format'
    result['passed'] = color_passed and fifo_passed
    result['documented_reference_difference'] = (not result['passed'] and
        (color_passed or color_reason is not None) and (fifo_passed or fifo_reason is not None))
    reasons = [r for r in (color_reason, fifo_reason) if r]
    result['difference_reason'] = ';'.join(reasons) if reasons else None
    if color_reason and 'reviewed_capture_only' in color_reason:
        result['capture_only_difference_review'] = True
        result['review_scope'] = ('Exact saved spatial color/depth fingerprint; '
                                 'a different capture requires review, not a tolerance')
    if case['kind'] == 'Scan':
        require(display_image is not None, 'Missing Play! display observation')
        if display_image.exists():
            w, h, rgba = read_png(display_image)
            result['display'] = compare_scan_image(case, w, h, rgba)
        else:
            observation = json.loads(display_image.with_name('play-display-observation.json').read_text())
            known_empty = (case['scenario'] == 'Enable' and case['arg'] == 0 or
                           case['scenario'] == 'BgPal' or
                           case['scenario'] == 'Format' and case['arg'] == 0x12)
            require(known_empty and observation['available'] is False and observation['code'] == 'NO_IMAGE',
                    'Unexpected missing Play! image')
            result['display'] = dict(passed=False, verified_pixels=0, available=False,
                documented_reference_difference=True,
                difference_reason='play_debugger_composition_has_no_disabled_circuit_or_psgpu24_image',
                observed_error=observation)
        result['passed'] &= result['display']['passed']
        result['documented_reference_difference'] &= result['display']['passed']
        alias = scan_alias_observation(case, ram)
        if alias is not None:
            result['alias_memory'] = alias
            result['passed'] &= alias['passed']
        play_scan_difference(case, ram, fifo, display_image, result)
        if case['scenario'] in ('Pal', 'BgPal'):
            private = json.loads(display_image.with_name('play-gs.json').read_text())['private_registers']
            mode = int(private['CRT_MODE'], 16)
            result['crt_mode_observation'] = dict(requested_cmod=3, actual_crt_mode=mode,
                note=('Direct SMODE1 writes retain Play! NTSC mode; its PAL clock is not established by the image'
                      if mode == 2 else 'Recorded CRT mode alone does not establish the reference field frequency'))
    return result


def expected_play_serial(cases, fifo_data, observations=None):
    text = (Path(__file__).resolve().parents[1] / 'tests/homebrew/homebrew-gs/expected.txt').read_text()
    failed = False
    for case in cases:
        if case['kind'] == 'Scan':
            observation = (observations or {}).get(case['name'], {})
            if not (observation.get('passed') or observation.get('documented_reference_difference')):
                return None, None
            actual, expected = fifo_data[case['name']], fifo_expected(case)
            name = case['name']
            event_expected = 0 if case['scenario'] == 'Stop' else 1
            event_ok = event_expected == 0  # No Play! feedback completion implementation.
            if not event_ok:
                text = text.replace(f'GS {name} EXTWINT actual=00000001 expected=00000001',
                                    f'GS {name} EXTWINT actual=00000000 expected=00000001')
                text = text.replace(f'GS {name} display events PASS', f'GS {name} display events FAIL')
            read_ok = actual == expected
            for i in (0, 1, 2, 95):
                a, e = struct.unpack_from('<I', actual, i * 4)[0], struct.unpack_from('<I', expected, i * 4)[0]
                text = text.replace(f'GS {name} read[{i:08x}] actual={e:08x} expected={e:08x}',
                                    f'GS {name} read[{i:08x}] actual={a:08x} expected={e:08x}')
            if not read_ok:
                text = text.replace(f'GS {name} read PASS', f'GS {name} read FAIL')
            failed |= not event_ok or not read_ok
            continue
        expected = fifo_expected(case)
        if expected is None:
            continue
        actual = fifo_data[case['name']]
        if actual == expected:
            continue
        if not (case['source_psm'] in (10, 0x32, 0x14, 0x24, 0x2c) and
                actual == struct.pack('<96I', *([0xdeadbeef] * 96))):
            return None, None
        name = case['name']
        for i in (0, 1, 2, 95):
            word = struct.unpack_from('<I', expected, i * 4)[0]
            old = f'GS {name} read[{i:08x}] actual={word:08x} expected={word:08x}'
            text = text.replace(old, f'GS {name} read[{i:08x}] actual=deadbeef expected={word:08x}')
        text = text.replace(f'GS {name} read PASS', f'GS {name} read FAIL')
        failed = True
    if failed:
        text = text.replace('GS suite PASS', 'GS suite FAIL')
    return text.encode(), int(failed)


def play_clut_observation(case, x, y):
    """Exact reviewed Play!/RADV fingerprints, separate from the GS oracle."""
    scenario = case['scenario']
    if scenario == 'Grid':
        xs = '0123103223013210103201233210230123013210012310323210230110320123'
        ys = '3210230110320123230132100123103223013210012310323210230110320123'
        eight = case['index_psm'] in (0x13, 0x1b)
        rgba8 = (0x7ffe5900,0x7ffd5a00,0x7ff75c06,0x7ff65107,0x7fef540e,0x7fee490f,0x7fdf441e,0x7fde791f,
                 0x7fbf643e,0x7fbe193f,0x7f7f247e,0x7f7ed97f,0x7f3fe4be,0x7f0ea9ef,0x7f00a3fd,0x7f00a4fe)
        rgba4 = (0x7ffe5900,0x7ffd5a00,0x7ffc5701,0x7ffb5802,0x7ffa5d03,0x7ff95e04,0x7ff85b05,0x7ff75c06,
                 0x7ff65107,0x7ff55208,0x7ff44f09,0x7ff3500a,0x7ff2550b,0x7ff1560c,0x7ff0530d,0x7fef540e)
        half8 = (0x7f000000,0x7f080008,0x7f390039,0x7f000841,0x7f39087b,0x7f001083,0x7f3918fe,0x7f002000,
                 0x7f3939fe,0x7f414100,0x7f7b7bfe,0x7f838300,0x7fbdbdfe,0x7fc5f683,0x7ff6fef6,0x7ffefefe)
        half4 = (0x7f000000,0x7f080008,0x7f100010,0x7f180018,0x7f200020,0x7f290029,0x7f310031,0x7f390039,
                 0x7f000841,0x7f08084a,0x7f100852,0x7f18085a,0x7f200862,0x7f29086a,0x7f310873,0x7f39087b)
        table = (rgba8 if eight else rgba4) if case['cpsm'] == 0 else (half8 if eight else half4)
        return (table[int(xs[x]) + 4 * int(ys[y])], 20), 'clut_float_normalization_and_16bit_expansion'
    observations = {
        'Csa8': (0x7fee490f, 'clut_index8_ignores_csa'),
        'Window16': (0x7f180018, 'clut_index8_load_ignores_csa_window'),
        'Partial': (0x7ffb5802, 'clut_cache_regions_do_not_retain_shared_partial_banks'),
        'DirtyLoad': (0x7f0000fe, 'clut_cache_invalidation_only_handles_selected_sprite_extents'),
        'Bilinear': (0x7f3f3f3f, 'clut_float_color_filter_and_truncation'),
        'Tcc': (0x400000fe, 'clut_float_texture_color_conversion'),
        'Alpha0': (0x3f834120, 'clut_float_normalization_and_16bit_expansion'),
        'Alpha1': (0xbf834120, 'clut_float_normalization_and_16bit_expansion'),
        'Aem': (0, 'clut_aem_incorrectly_suppresses_alpha_one_black'),
    }
    if scenario == 'Simple':
        observation = (0x7f0000fe if case['cpsm'] == 0 else 0x7f834120,
                       'clut_float_normalization_and_16bit_expansion')
    elif scenario == 'Canary':
        observation = ({0x1b: 0x0ca0b1c2, 0x24: 0xaca0b1c2, 0x2c: 0xd4a0b1c2}[case['index_psm']],
                       'float_direct_texture_color_conversion')
    elif scenario in ('Keep', 'Cond0', 'Cond1', 'Flush', 'SharedCbp', 'DirtyKeep', 'Stq'):
        observation = (0x7f0000fe, 'clut_float_texture_color_conversion')
    elif scenario in ('Reload', 'Diff0', 'Diff1', 'Always0', 'Always1', 'Tex2', 'Shared', 'IndexUpdate'):
        observation = (0x7f00fe00, 'clut_float_texture_color_conversion')
    else:
        observation = observations.get(scenario)
    return ((observation[0], 20), observation[1]) if observation else (None, None)


def play_primitive_observation(case, x, y):
    """Reviewed fixed-driver observations; these never replace the GS oracle.

    Prim_Point/Prim_Line use Vulkan's default point/line rasterization and the
    shared vertex shader converts unsigned depth to float. These controlled
    ties differ from the software GS DDA; B32 0xfedcba98 becomes 0xfedcbb00.
    """
    scenario = case['scenario']
    if scenario in ('Points', 'AaPoint'):
        pixel = (0x80000080, 0xfedcbb00) if (x,y) in ((1,1),(2,2),(3,3),(4,4)) else (0,10)
        return pixel, 'play_vulkan_point_half_ties_and_float_B32_depth'
    if re.fullmatch(r'Line[0-7]', scenario):
        points = (((1,1),(2,1),(3,2),(4,2)), ((2,1),(3,2),(4,2),(5,3)),
                  ((1,1),(1,2),(2,3),(2,4)), ((1,2),(2,3),(2,4),(3,5)),
                  ((4,3),(2,4),(3,4),(1,5)), ((4,3),(5,3),(2,4),(3,4)),
                  ((5,1),(4,2),(4,3),(3,4)), ((4,2),(4,3),(3,4),(3,5)))
        pixel = (0x80402010, 0xfedcbb00) if (x,y) in points[int(scenario[-1])] else (0,10)
        return pixel, 'play_vulkan_line_ties_and_float_B32_depth'
    if scenario == 'Packed':
        return ((0x80000080,0xfedcbb00) if (x,y)==(2,3) else (0,10)), 'play_float_B32_depth'
    if scenario == 'Flat':
        return primitive_expected('Gouraud', x, y), 'play_line_flat_color_not_provoking_vertex'
    if scenario == 'Strip':
        pixel = (0,10)
        if y == 1 and 1 <= x <= 4:
            pixel = (0x80000080,20)
        elif y == 5 and 2 <= x <= 5:
            pixel = ((0x80600020,0x80400040,0x80200060,0x80000080)[x-2],30)
        return pixel, 'play_line_flat_color_not_provoking_vertex'
    if scenario in ('Uv', 'Stq'):
        palette = (0x7f0000fe,0x7f00fe00,0x7ffe0000,0x7f00fefe,
                   0x7ffe00fe,0x7ffefe00,0x7f7f7f7f,0x7ffefefe)
        pixel = (palette[(0,0,1,2,2,3,3,3)[x] if scenario == 'Stq' else x],20) if y == 1 and x < 8 else (0,10)
        return pixel, 'play_float_texture_color_conversion'
    if scenario == 'Fog':
        return ((0x80000080,20) if y == 1 and 1 <= x <= 4 else (0,10)), 'play_line_does_not_publish_fog_attribute'
    if scenario in ('AaLine', 'AaAbe', 'AaAlpha', 'AaPabe', 'AaTest', 'AaZbOnly'):
        pixel = ((0x40000040 if scenario == 'AaAlpha' else 0x80000080),0xfedcbb00) if y == 1 and 1 <= x <= 4 else (0,10)
        return pixel, 'play_vulkan_has_no_AA1_coverage_or_edge_Z_write_mask'
    if scenario in ('AaTriangle', 'AaTriangleReverse'):
        return primitive_expected('Triangle', x, y), 'play_vulkan_has_no_AA1_coverage_or_edge_Z_write_mask'
    return None, None


def play_mip_observation(case, x, y):
    """Fixed-source Play! mip observations, separate from GS acceptance.

    SetupRenderingContext truncates static K and enables linear filtering only
    when both MMAG and MMIN are linear. Dynamic selection truncates after a
    -0.03125 bias; Prim_Sprite and Prim_Point publish Q=1 to that shader.
    """
    palette = (0x7f0000fe,0x7f00fe00,0x7ffe0000,0x7f00fefe,
               0x7ffe00fe,0x7ffefe00,0x7f7f7f7f)
    k, arg = case['scenario'], case['arg']
    if k == 'Fixed':
        return (palette[arg],20), 'play_float_texture_color_conversion'
    if k in ('Min','MagPoint','MagLinear','MxlZero'):
        return (palette[2],20), 'play_static_mip_truncation_filter_conjunction_and_no_trilinear'
    if k in ('KMin','KMax','StqFixed'):
        return (palette[0 if k == 'KMin' else 6 if k == 'KMax' else arg],20), 'play_float_texture_color_conversion'
    if k == 'Fst':
        return (palette[1],20), 'play_dynamic_mip_bias_and_FST_mode_handling'
    if k in ('Scale','Dynamic','DynamicK','SpriteQ'):
        return (palette[0],20), 'play_sprite_discards_Q_before_dynamic_LOD'
    if k in ('Triangle','Strip','Fan','Line','Point'):
        pixel = (0,10) if k == 'Line' and y != 8 or k == 'Point' and (x,y) != (8,8) else (palette[0],20)
        return pixel, 'play_point_discards_STQ' if k == 'Point' else 'play_dynamic_mip_truncation_and_negative_bias'
    if k == 'Format':
        psm = case['texture_psm']
        color = 0x0000fefe if psm == 0x31 else 0x7ffefefe if psm == 0x32 else palette[3]
        return (color,20), ('play_z24_texture_omits_texa_expansion' if psm == 0x31 else
                            'play_z16_upload_falls_through_to_32bit_input' if psm == 0x32 else
                            'play_float_texture_and_16bit_expansion' if psm in (2, 10, 0x3a) else
                            'play_float_texture_color_conversion')
    if k == 'Mtba':
        return (palette[1],20), ('play_float_texture_color_conversion' if arg == 1 else
                                'play_mtba_halves_height_twice_and_uses_logical_storage_size')
    if k == 'MtbaNonrect':
        # Wrong width*height MTBA selects 0x201a00 instead of 0x205400.
        # Explicit preceding CT16 uploads leave 0x801f801f there; the saved
        # raw RAM and all 4096 output pixels verify this exact observation.
        return (0x7f1e7f1e,20), 'play_mtba_non_square_addresses_read_previous_controlled_upload'
    if k in ('MtbaTex2','MtbaLate'):
        return (0x7f3f1f0f,20), 'play_float_texture_color_conversion'
    if k == 'MtbaTail':
        return (palette[6],20), 'play_float_texture_color_conversion'
    if k == 'Context':
        return (0x7f3f1f0f if x >= 32 else palette[1],20), 'play_float_texture_color_conversion'
    if k == 'Dirty':
        return (palette[2] if x >= 32 else palette[3],20), 'play_float_texture_color_conversion'
    if k in ('Alias','Evict','Wrap','RegionClamp','RegionRepeat','ZeroBw'):
        level = {'Alias':2,'Evict':3,'Wrap':3,'RegionClamp':4,'RegionRepeat':5,'ZeroBw':0}[k]
        return (palette[level],20), 'play_float_texture_color_conversion'
    return None, None


def play_boundary_difference(case, ram):
    colors = {
        'Clamp': 0x7f000505 if case['arg'] else 0x7f000303,
        'Repeat': 0x7f000505 if case['arg'] else 0x7f000303,
        'NominalRepeat': 0x7f000202, 'NominalClamp': 0x7f000202,
        'Stq': 0x7f000404, 'Linear': 0x7f000404,
        'MipClamp': 0x7f0f0202 if case['arg'] else 0x7f0f0101,
        'MipRepeat': 0x7f0f0202, 'Wrap': 0, 'Indexed': 0x7f00fefe,
        'Context': 0x7f000303,
    }
    scenario = case['scenario']
    def observed(x):
        return 0x7f000505 if scenario == 'Context' and x >= 32 else colors[scenario]
    if all(ram_pixel(case, ram, x, y) == (observed(x), 20)
           for y in range(64) for x in range(64)):
        return ('play_vulkan_addresses_do_not_wrap_at_4mib' if scenario == 'Wrap' else
                'play_float_direct_texture_conversion_after_region_or_mip_addressing')
    return None


def play_raster_difference(case, ram):
    # Three screen-pixel-interlock alias captures contain spatial corruption.
    # Review the exact complete observation, never a tolerance or arbitrary
    # mixture of plausible colors. A different future capture requires review.
    fingerprints = {
        'raw_repeat_blend_ct32': '5361c7769c41f992f99887ebef3e59b3847ca93f290d2b86c56fd325cf97dd1b',
        'raw_repeat_blend_ct24': '1c7a69eb000c093c092c1d4b795720bdf10b01406a61b0ce692a9c65426fec9c',
        'raw_z16_greater': 'b0991c975f9b31370716891e795d734a39f5578bec804295397be62a7d787936',
    }
    if case['name'] in fingerprints:
        height = 96 if case['scenario'] == 'Repeat' else 64
        observed = b''.join(struct.pack('<I', ram_pixel(case, ram, x, y)[0])
                            for y in range(height) for x in range(64))
        observed += b''.join(struct.pack('<I', ram_pixel(case, ram, x, y)[1])
                             for y in range(64) for x in range(64))
        if hashlib.sha256(observed).hexdigest() == fingerprints[case['name']]:
            return 'play_reviewed_capture_only_pixel_interlock_does_not_order_physical_aliases'
        return None
    if case['scenario'] != 'Shared':
        return None
    psm, arg = case['color_psm'], case['arg']
    initial = 0xab00000a if psm == 1 else 10
    color = initial if arg in (3, 5, 8) else 0x2191 if psm in (2, 10) else 0xab446688 if psm == 1 else 0x00446688 if arg in (6, 9) else 0x40446688
    def observed(x, y):
        # Z->Z local copies have no format arm in the pinned Play! shader.
        # Its missing Z16 upload arm also leaves the earlier high halfwords.
        depth = 0xab00 if psm == 2 and x & 8 else initial
        return (color if psm == 2 or y < 32 else initial), depth
    if all(ram_pixel(case, ram, x, y) == observed(x, y)
           for y in range(64) for x in range(64)):
        return 'play_shared_storage_and_unimplemented_depth_local_copy' + (
            ';play_z16_upload_falls_through_to_32bit_input' if psm == 2 else '')
    return None


def play_difference(case, ram):
    """Recognize exact reviewed observations, without changing the GS oracle.

    These fingerprints describe this fixed reference implementation/driver,
    not allowed error tolerances. Any other pixel or depth remains a failure.
    See doc/gs-vulkan.md for the source evidence and literal failing results.
    """
    kind = case['kind']
    reason = None
    if kind == 'Boundary':
        return play_boundary_difference(case, ram)
    if kind == 'Raster':
        return play_raster_difference(case, ram)
    if kind == 'Mip':
        observation, reason = play_mip_observation(case, 0, 0)
        if observation is not None and all(
                ram_pixel(case, ram, x, y) == play_mip_observation(case, x, y)[0]
                for y in range(64) for x in range(64)):
            return reason
        return None
    if kind == 'Primitive':
        observation, reason = play_primitive_observation(case, 0, 0)
        if observation is not None and all(
                ram_pixel(case, ram, x, y) == play_primitive_observation(case, x, y)[0]
                for y in range(64) for x in range(64)):
            return reason
        return None
    if kind == 'Transfer':
        if case['scenario'].startswith('Overlap'):
            tables = {
                'Overlap0': ('01234567' '18888888' '29999999' '30000000' '40000000' '50000000' '60000000' '70000000'),
                'Overlap1': ('01234567' '10123456' '21888888' '32999999' '43000000' '54000000' '65000000' '76000000'),
                'Overlap2': ('01234567' '10123456' '21012345' '32188888' '43299999' '54300000' '65400000' '76500000'),
                'Overlap3': ('01234567' '10123456' '21012345' '32101234' '43218888' '54329999' '65430000' '76540000'),
            }
            palette = (0x7f0000fe, 0x7f00fe00, 0x7ffe0000, 0x7f00fefe,
                       0x7ffe00fe, 0x7ffefe00, 0x7f7f7f7f, 0x7ffefefe,
                       0xbf7fc001, 0x7f000000)
            indices = tables[case['scenario']]
            if all(ram_pixel(case, ram, x, y) == (palette[int(indices[(y // 8) * 8 + x // 8])], 20)
                   for y in range(64) for x in range(64)):
                return 'play_local_transfer_snapshot_and_direction_handling'
            return None
        observations = {
            'move_ct32_z32': (0, 'play_local_transfer_has_no_z_destination_case'),
            'move_z32_ct32': (0, 'play_local_transfer_has_no_z_source_case'),
            'move_ct24_z24': (0, 'play_local_transfer_has_no_z_destination_case'),
            'move_z24_ct24': (0x3f000000, 'play_local_transfer_has_no_z_source_case'),
            'move_ct16_ct16s': (0xbf9c31ee, 'play_local_transfer_has_no_ct16s_destination_case'),
            'move_ct16s_z16s': (0x3f000000, 'play_local_transfer_has_no_ct16s_or_z16s_case'),
            'move_t8_t8h': (0x7f00fe00, 'play_float_direct_texture_conversion'),
            'move_t4_t4hh': (0x7f00fe00, 'play_float_direct_texture_conversion'),
            'hwreg_upload32': (0xbf7f3f1f, 'play_float_direct_texture_conversion'),
            'hwreg_image24': (0x3f3f1f7f, 'play_hwreg_image24_discards_partial_pixel_bytes'),
            'hwreg_abort24_prefix': (0xbf436554, 'play_float_direct_texture_conversion'),
        }
        observation = observations.get(case['name'])
        if observation and all(ram_pixel(case, ram, x, y) == (observation[0], 20)
                               for y in range(64) for x in range(64)):
            return observation[1]
        return None
    if kind == 'Memory':
        if case['name'] == 'frame_z16':
            # Missing Z16 cases in Play!'s framebuffer packing/write dispatch
            # fall through to 32-bit writes; the full sequential RAM result is
            # deliberately kept separate from the GS literal expectation.
            def observation(x, y):
                return ((0x4044 if y < 32 else 0xab44) if x & 8 else 0x6688, 20)
            if all(ram_pixel(case, ram, x, y) == observation(x, y)
                   for y in range(64) for x in range(64)):
                return 'play_z16_framebuffer_falls_through_to_32bit_writes'
            return None
        observations = {
            'texture_ct16s': (0xbf834120, 'play_float_texture_and_16bit_expansion'),
            'texture_z32': (0xbf7f3f1f, 'play_float_direct_texture_conversion'),
            'texture_z24': (0x007f3f1f, 'play_z24_texture_omits_texa_expansion'),
            'texture_z16': (0x3f830800, 'play_z16_upload_falls_through_to_32bit_input'),
            'texture_z16s': (0xbf834120, 'play_float_texture_and_16bit_expansion'),
            'texture_z16s_aem_alpha': (0, 'play_aem_clears_alpha_one_black'),
            'texture_vram_wrap': (0, 'play_vulkan_addresses_do_not_wrap_at_4mib'),
            'texture_vram_wrap_invalidate': (0, 'play_vulkan_addresses_do_not_wrap_at_4mib'),
            'clut_vram_wrap': (0, 'play_vulkan_addresses_do_not_wrap_at_4mib'),
            't8_narrow_alias_upload': (0x7f00fe00, 'play_float_direct_texture_conversion'),
            't4_narrow_alias_upload': (0x7f00fe00, 'play_float_direct_texture_conversion'),
            'upload_row_page_alias': (0x7f00fe00, 'play_float_direct_texture_conversion'),
        }
        observation = observations.get(case['name'])
        if observation and all(ram_pixel(case, ram, x, y) == (observation[0], 20)
                               for y in range(64) for x in range(64)):
            return observation[1]
        return None
    if kind == 'Pipeline':
        observations = {
            'fog_zero': (0x800f1f2f, 20, 'play_float_fog_endpoint_conversion'),
            'fog_maximum': (0x80c08040, 20, 'play_fog_normalizes_coefficient_by_255'),
            'fog_sprite_second': (0x800f1f2f, 20, 'play_float_fog_endpoint_conversion'),
            'fog_texture': (0x7f685038, 20, 'play_texture_alpha_conversion_before_fog'),
            'dither_triangle_grid': (0xc1ef, 20, 'play_vulkan_ignores_dither_matrix'),
            'dither_triangle_wrap_low': (0x8000, 20, 'play_vulkan_ignores_dither_matrix'),
            'dither_triangle_wrap_high': (0xffff, 20, 'play_vulkan_ignores_dither_matrix'),
        }
        observation = observations.get(case['name'])
        if observation and all(ram_pixel(case, ram, x, y) == observation[:2]
                               for y in range(64) for x in range(64)):
            return observation[2]
        return None
    if kind == 'Pixel':
        observations = {
            'date24_zero_rejected': (0xab446688, 20, 'ct24_date_unsupported_in_play_shader'),
            'pabe_low_skips': (0x7f436587, 20, 'play_vulkan_has_no_pabe_gate'),
            'pabe_fba_after_blend': (0xc02a445d, 20, 'play_vulkan_has_no_pabe_gate'),
            'pabe_texture_alpha': (0xbf5b85b0, 20, 'play_float_texture_color_before_blend'),
            'pabe_context_one': (0x7f436587, 20, 'play_vulkan_has_no_pabe_gate'),
        }
        observation = observations.get(case['name'])
        if observation and all(ram_pixel(case, ram, x, y) == observation[:2]
                               for y in range(64) for x in range(64)):
            return observation[2]
        return None
    if kind == 'Clut':
        _, reason = play_clut_observation(case, 0, 0)
        if reason and all(ram_pixel(case, ram, x, y) == play_clut_observation(case, x, y)[0]
                          for y in range(64) for x in range(64)):
            return reason
        return None
    if kind == 'Unsigned':
        reason = 'float_depth_loses_adjacent_b32_values'
        alternate = lambda x: (0x80112233, 0x80000000)
    elif kind == 'Rgb16':
        reason = 'rgb_only_preserves_ct16_alpha_instead_of_fb_only'
        alternate = lambda x: (0xa191, 10)
    elif kind in ('StqAd', 'Packed', 'ResetQ', 'Reglist', 'Uv', 'ContextStq'):
        reason = 'float_texture_color_conversion_loses_one'
        alternate = lambda x: (0x7ffe0000, 20)
    elif kind in ('TriangleQ', 'StripQ', 'FanQ'):
        reason = 'float_texture_color_and_shifted_sample_boundaries'
        alternate = lambda x: ((0x7f0000fe if x < 17 else 0x7f00fe00 if x < 33
                                else 0x7ffe0000 if x < 48 else 0x7f00fefe), 20)
    elif kind == 'SpriteQ':
        reason = 'sprite_endpoint_q_and_float_texture_color'
        alternate = lambda x: (0x7ffe0000 if x == 0 else 0x7f00fe00, 20)
    if reason and all(ram_pixel(case, ram, x, y) == alternate(x)
                      for y in range(64) for x in range(64)):
        return reason
    return None


def pcsx2_observation_accepted(result):
    primary = result['passed'] or result.get('documented_reference_difference', False)
    secondary = result.get('secondary_hardware_vulkan')
    return primary and (secondary is None or secondary['passed'] or
                        secondary.get('documented_reference_difference', False))


def summarize_suite(report):
    report['all_references_match_literals'] = all(
        c['play']['passed'] and c['pcsx2']['passed'] and
        c['pcsx2'].get('secondary_hardware_vulkan', {'passed': True})['passed']
        for c in report['cases'])
    report['documented_play_differences'] = [
        {'name': c['name'], 'reason': c['play']['difference_reason']}
        for c in report['cases'] if c['play'].get('documented_reference_difference')]
    report['documented_pcsx2_differences'] = [
        {'name': c['name'], 'reason': c['pcsx2']['difference_reason']}
        for c in report['cases'] if c['pcsx2'].get('documented_reference_difference')]
    report['documented_pcsx2_hardware_differences'] = [
        {'name': c['name'], 'reason': c['pcsx2']['secondary_hardware_vulkan']['difference_reason']}
        for c in report['cases'] if c['pcsx2'].get('secondary_hardware_vulkan', {}).get('documented_reference_difference')]
    displays = [c for c in report['cases'] if 'display' in c['play']]
    report['display_observations'] = dict(cases=len(displays),
        play_literal_matches=sum(c['play']['display']['passed'] for c in displays),
        play_no_image=sum(c['play']['display'].get('available') is False for c in displays),
        pcsx2_software_literal_matches=sum(c['pcsx2']['display']['passed'] for c in displays),
        pcsx2_hardware_literal_matches=sum(c['pcsx2']['secondary_hardware_vulkan']['display']['passed'] for c in displays),
        pcsx2_hardware_no_image=sum(c['pcsx2']['secondary_hardware_vulkan']['display'].get('available') is False for c in displays))
    report['passed'] = all(c['passed'] for c in report['cases'])
    report['status'] = ('accepted_with_documented_reference_differences'
                        if report['passed'] and (report['documented_play_differences'] or report['documented_pcsx2_differences'])
                        else 'passed' if report['passed'] else 'failed')


def pcsx2_fifo_capture(command, root, env, expected_captures=4):
    command = pcsx2_software_command(command, root)
    debugger = shutil.which('gdb')
    require(debugger, 'Controlled PCSX2 FIFO validation requires gdb')
    with Path(command[0]).open('rb') as binary:
        header = binary.read(20)
    require(header[:4] == b'\x7fELF' and header[5] == 1, 'Unsupported reference binary format')
    machine = struct.unpack_from('<H', header, 18)[0]
    registers = {62: ('rdi', 'rsi'), 183: ('x0', 'x1')}.get(machine)
    require(registers is not None, 'Unsupported controlled reference FIFO host ABI')
    script = root / 'capture.gdb'
    program = """set pagination off
set confirm off
set debuginfod enabled off
set print thread-events off
python
import gdb, json
from pathlib import Path
root = Path(ROOT)
captures = []
fields = []
software_threads = []
class SoftwareConfigured(gdb.Breakpoint):
 def stop(self):
  software_threads.append(int(gdb.parse_and_eval('$rsi')) & 0xffffffff)
  return False
for prefix in ('isa_avx::', 'isa_avx2::', ''):
 try:
  SoftwareConfigured(prefix + 'GSRendererSW::GSRendererSW(int)', internal=True)
 except gdb.error:
  pass
class Returned(gdb.FinishBreakpoint):
 def __init__(self, pointer, length):
  super().__init__(gdb.newest_frame(), internal=True)
  self.pointer, self.length = pointer, length
 def stop(self):
  data = bytes(gdb.selected_inferior().read_memory(self.pointer, self.length))
  name = 'fifo-' + str(len(captures)) + '.bin'
  (root / name).write_bytes(data)
  captures.append(name)
  return False
class Started(gdb.Breakpoint):
 def stop(self):
  Returned(int(gdb.parse_and_eval('$rdi')), int(gdb.parse_and_eval('$rsi')) * 16)
  return False
Started('GSInitAndReadFIFO(unsigned char*, unsigned int)', internal=True)
class VSynced(gdb.Breakpoint):
 def stop(self):
  fields.append(int(gdb.parse_and_eval('$rdi')) & 1)
  return False
VSynced('GSvsync(unsigned int, bool)', internal=True)
end
run
python
(root / 'fifo-captures.json').write_text(json.dumps(captures, indent=2))
(root / 'field-captures.json').write_text(json.dumps(fields, indent=2))
(root / 'renderer-config.json').write_text(json.dumps(dict(software_threads=software_threads), indent=2))
end
""".replace('Path(ROOT)', 'Path(' + repr(str(root.resolve())) + ')')
    program = program.replace('$rdi', '$' + registers[0]).replace('$rsi', '$' + registers[1])
    script.write_text(program)
    (root / 'fifo-capture-abi.json').write_text(json.dumps(
        {'elf_machine': machine, 'argument_registers': registers, 'size_unit': 'QWC',
         'script_sha256': hashlib.sha256(program.encode()).hexdigest()}, indent=2) + '\n')
    env = dict(env, DEBUGINFOD_URLS='')
    with (root / 'runtime.log').open('wb') as log:
        subprocess.run([debugger, '-nx', '-batch', '-x', str(script), '--args'] + command,
                       env=env, stdout=log, stderr=subprocess.STDOUT, check=True, timeout=60)
    names = json.loads((root / 'fifo-captures.json').read_text())
    require(len(names) == expected_captures, 'PCSX2 did not return all controlled FIFO requests')
    if command[command.index('-renderer') + 1] == 'sw':
        pcsx2_software_config(root)
    return [(root / name).read_bytes() for name in names]


def scan_observation_reads(case):
    reads = [dict(name='root-color', base=0, pitch=64, width=64, height=64, psm=0, bytes=16384),
             dict(name='root-depth', base=0x100000, pitch=64, width=64, height=64, psm=0x30, bytes=16384)]
    if case['scenario'] in ('WrapDest', 'Overlap'):
        reads.append(dict(name='feedback-destination',
                          base=0x3fff00 if case['scenario'] == 'WrapDest' else 0x200000,
                          pitch=64, width=64, height=64, psm=0, bytes=16384))
    if case['scenario'] == 'Format' and case['arg'] == 0x12:
        reads.append(dict(name='psgpu24-physical-source', base=0x200000, pitch=128,
                          width=96, height=64, psm=2, bytes=12288))
    return reads


def pcsx2_expected_scan_fields(steps):
    result, current = [], 0
    for step in steps:
        require(step['private'][6] & 1 == step['private'][2] & 1,
                'Controlled interlace input must publish SYNCV.VFP parity')
        guards = step['fields'] >> 8
        for field in (() if not guards else (0,) if guards == 1 else (1, 0)):
            result.append(field ^ 1)
            current = field
        for _ in range(step['fields'] & 255):
            current = current ^ 1 if step['private'][2] & 1 else 0
            result.append(current ^ 1)
    return result


def compare_scan_image(case, width, height, rgba, fixed_canvas=False):
    native_width, native_height = scan_image_extent(case)
    if fixed_canvas:
        # PCSX2 includes the virtual CRT canvas. ReEmotion presents the enabled
        # DISPLAY bounding rectangle. Check the entire image under each policy.
        expected_extent = (640, 512 if case['scenario'] == 'BgPal' else
                           256 if case['scenario'] == 'Pal' else
                           448 if case['scenario'] in ('Field', 'Frame', 'FieldToFrame', 'History', 'ModeHistory') else 224)
    else:
        expected_extent = native_width, native_height
    require(len(rgba) == width * height * 4, 'Incomplete display observation')
    mismatches, first = 0, []
    for y in range(height):
        for x in range(width):
            expected = (scan_image_expected(case, x, y) if x < native_width and y < native_height
                        else 0xff00ff00)
            actual = struct.unpack_from('<I', rgba, (y * width + x) * 4)[0]
            if actual != expected:
                mismatches += 1
                if len(first) < 8:
                    first.append(dict(x=x, y=y, actual=hex(actual), expected=hex(expected)))
    return dict(passed=(width, height) == expected_extent and mismatches == 0,
                actual_extent=[width, height], expected_extent=list(expected_extent),
                mismatched_pixels=mismatches, verified_pixels=width * height,
                first_mismatches=first,
                presentation_policy='fixed_virtual_crt_canvas' if fixed_canvas else 'enabled_display_bounding_rectangle')


def pcsx2_scan_display_difference(case, width, height, pixels, result, renderer='sw'):
    """Full-image profiles for the pinned host bilinear/weave policy only."""
    kind = case['scenario']
    # HW target upload applies RTA_CORRECTION (alpha / (128.25/255)).
    # Input64 becomes127 in UNORM8; the shared display merge doubles it again,
    # producing254/255 rather than SW's128/255. Check the complete image.
    hardware_alpha = {'scan_rc1': 0xff0001fe, 'scan_source_alpha_64': 0xff0100fe,
                      'scan_controls_0': 0xff0100fe, 'scan_controls_2': 0xff0100fe,
                      'scan_controls_4': 0xff0001fe, 'scan_controls_6': 0xff0001fe}
    if renderer == 'vulkan' and case['name'] in hardware_alpha and not result['passed']:
        if (width, height) == tuple(result['expected_extent']) and all(
                struct.unpack_from('<I', pixels, (y * width + x) * 4)[0] ==
                (hardware_alpha[case['name']] if x < 64 and y < 64 else 0xff00ff00)
                for y in range(height) for x in range(width)):
            result['documented_reference_difference'] = True
            result['difference_reason'] = 'pinned_pcsx2_hardware_scaled_alpha_is_doubled_again_by_display_merge'
        return
    if result['passed'] or kind not in ('Frame', 'ModeHistory', 'HMag', 'VMag'):
        return
    if (width, height) != tuple(result['expected_extent']):
        return
    def mix(a, b, weight):
        return 0xff000000 | sum((((a >> shift & 255) * (4 - weight) +
                                 (b >> shift & 255) * weight + 2) // 4) << shift
                                for shift in (0, 8, 16))
    def observed(x, y):
        if kind == 'Frame':
            if x >= 64 or y >= 64: return 0xff00ff00
            row = y // 2
            return mix(SCAN_COLORS[max(row - 1, 0) & 7], SCAN_COLORS[row & 7], 3)
        if kind == 'ModeHistory':
            if x >= 64 or y >= 64: return 0xff00ff00
            if not y & 1: return 0xffff0000
            return 0xff0000ff if y < 4 else 0xffbf0040 if y == 5 else 0xffff0000
        coordinate, other = (x, y) if kind == 'HMag' else (y, x)
        if coordinate < 2 or coordinate >= 130 or other >= 64: return 0xff00ff00
        q, weight = divmod(2 * (coordinate - 2) - 1, 4)
        return mix(SCAN_COLORS[max(0, min(63, q)) & 7],
                   SCAN_COLORS[max(0, min(63, q + 1)) & 7], weight)
    if all(struct.unpack_from('<I', pixels, (y * width + x) * 4)[0] == observed(x, y)
           for y in range(height) for x in range(width)):
        result['documented_reference_difference'] = True
        result['difference_reason'] = ('pinned_pcsx2_host_weave_retains_mode_history_and_bilinear_frame_phase'
                                       if kind == 'ModeHistory' else
                                       'pinned_pcsx2_host_merge_bilinear_magnification_and_frame_phase')


def saved_pcsx2_scan_observation(args, case, root):
    steps = json.loads((root / 'input-schedule.json').read_text())
    require(json.loads((root / 'field-captures.json').read_text()) == pcsx2_expected_scan_fields(steps),
            'PCSX2 renderer did not observe the scheduled CSR field sequence')
    reads = scan_observation_reads(case)
    captures = [(root / f'fifo-{i}.bin').read_bytes() for i in range(1 + len(reads))]
    require(len(captures[0]) == 384 and all(len(c) == r['bytes'] for c, r in zip(captures[1:], reads)),
            'Incomplete PCSX2 display/feedback FIFO observations')
    color, depth = captures[1:3]
    def pixel(x, y):
        at = (y * 64 + x) * 4
        return struct.unpack_from('<I', color, at)[0], struct.unpack_from('<I', depth, at)[0]
    result = compare_suite(case, pixel)
    result['fifo'] = compare_fifo(case, captures[0])
    result['diagnostic_reads'] = reads
    extras = []
    for read, data in zip(reads[2:], captures[3:]):
        expected = (b''.join(struct.pack('<H', (0x5511, 0x22aa, 0x6644)[x % 3])
                             for y in range(64) for x in range(96))
                    if read['name'] == 'psgpu24-physical-source' else
                    b''.join(struct.pack('<I', 0x8000ffff if case['scenario'] == 'WrapDest' else
                                        SCAN_COLORS[max(x - 1, 0) & 7])
                             for y in range(64) for x in range(64)))
        offsets = [n for n, (a, b) in enumerate(zip(data, expected)) if a != b]
        extras.append(dict(name=read['name'], passed=not offsets, mismatched_bytes=len(offsets),
                           verified_bytes=len(data), first_offsets=offsets[:16]))
    result['additional_memory'] = extras
    selection = json.loads((root / 'display-selection.json').read_text())
    if selection['image'] is None:
        require(case['scenario'] == 'Format' and case['arg'] == 0x12 and selection['renderer'] == 'vulkan',
                'Unexpected missing PCSX2 display observation')
        result['display'] = dict(passed=False, available=False, verified_pixels=0,
            documented_reference_difference=True,
            difference_reason='pinned_pcsx2_hardware_has_no_output_target_for_controlled_psgpu24_input')
    else:
        w, h, pixels = read_png(root / selection['image'])
        result['display'] = compare_scan_image(case, w, h, pixels, fixed_canvas=True)
        pcsx2_scan_display_difference(case, w, h, pixels, result['display'], selection['renderer'])
    result['passed'] &= result['fifo']['passed'] and result['display']['passed'] and all(e['passed'] for e in extras)
    pcsx2_scan_difference(case, captures, result, selection['renderer'])
    result['artifact_directory'] = str(root.resolve().relative_to(args.output_dir.resolve()))
    return result


def pcsx2_scan_difference(case, captures, result, renderer='sw'):
    """A strict missing-write profile, separate from the literal GS result.

    SW GetFeedbackOutput only returns a matching display source texture. The
    merge pass does not store it into GSLocalMemory. HW obtains a display cache
    target but these controlled inputs likewise have no canonical feedback
    write observable through the real transfer path. Do not infer written RAM
    from a screenshot or accept an arbitrary mismatch as a reference gap.
    """
    def unchanged(x, y):
        if case['scenario'] == 'RenderAlias':
            return 0x4088111a if renderer == 'vulkan' else 0x40881119
        if case['scenario'] == 'UploadAlias' and y == 0 and x < 8: return 0x8000ff00
        return 0x80112233
    expected_root = b''.join(struct.pack('<I', unchanged(x, y))
                             for y in range(64) for x in range(64))
    def read_word(x, y):
        if case['scenario'] == 'Overlap': return SCAN_COLORS[x & 7]
        if case['scenario'] == 'WrapDest': return 0 if x < 8 and y < 8 else 0x80112233
        return unchanged(x, y)
    expected_fifo = b''.join(struct.pack('<I', read_word(x, y))
                             for y in range(6) for x in range(16))
    if renderer == 'vulkan' and case['scenario'] == 'WrapDest':
        # The first wrapped read does not materialize the low-address dirty
        # render target. The explicit following root read does; the later
        # complete wrapped diagnostic then observes that materialized data.
        expected_fifo = bytes(384)
    extra_matches = True
    if case['scenario'] in ('WrapDest', 'Overlap'):
        extra_matches = captures[3] == b''.join(struct.pack('<I', read_word(x, y))
                                                for y in range(64) for x in range(64))
    elif case['scenario'] == 'Format' and case['arg'] == 0x12:
        extra_matches = all(r['passed'] for r in result['additional_memory'])
    matches = (captures[0] == expected_fifo and captures[1] == expected_root and
               captures[2] == struct.pack('<I', 10) * 4096 and extra_matches)
    result['observed_canonical_feedback_write_absent'] = matches
    if not result['passed'] and matches and (result['display']['passed'] or
                                            result['display'].get('documented_reference_difference', False)):
        result['documented_reference_difference'] = True
        result['difference_reason'] = 'pinned_pcsx2_feedback_has_no_canonical_local_memory_commit'
        if not result['display']['passed']:
            result['difference_reason'] += ';' + result['display']['difference_reason']
        if renderer == 'vulkan' and case['scenario'] == 'RenderAlias':
            result['difference_reason'] += ';pinned_pcsx2_hardware_blend_rounds_half_byte_up'
        if renderer == 'vulkan' and case['scenario'] == 'WrapDest':
            result['difference_reason'] += ';pinned_pcsx2_hardware_wrapped_fifo_does_not_materialize_low_address_target'


def pcsx2_scan_case(args, case, stream, root, steps, renderer='sw'):
    root = root.resolve()
    root.mkdir(parents=True, exist_ok=True)
    reads = scan_observation_reads(case)
    (root / 'diagnostic-reads.json').write_text(json.dumps(
        dict(purpose='read-only post-input observations; no extra draw or VSync', reads=reads), indent=2) + '\n')
    (root / 'diagnostic-input.gif').write_bytes(b''.join(pcsx2_read_packet(r) for r in reads))
    (root / 'input-schedule.json').write_text(json.dumps(steps, indent=2) + '\n')
    dump = root / (case['name'] + '.gs')
    pcsx2_dump(dump, stream, read_qwc=24, scan_steps=steps, observation_reads=reads)
    settings = root / 'reference.ini'
    settings.write_text('[EmuCore/GS]\nScreenshotSize = 2\nlinear_present_mode = 0\n'
                        'deinterlace_mode = 3\npcrtc_antiblur = false\npcrtc_offsets = true\n'
                        'upscale_multiplier = 1\nUserHacks = false\n')
    command = [str(args.pcsx2_gsrunner.resolve()), '-surfaceless', '-renderer', renderer,
               '-swthreads', '0', '-loop', '1', '-ini', str(settings),
               '-dumpdir', str(root / 'images'), '-logfile', str(root / 'emulog.txt'), str(dump)]
    env = reference_environment(args.output_dir / ('pcsx2-' + renderer + '-state'))
    captures = pcsx2_fifo_capture(command, root, env, expected_captures=1 + len(reads))
    (root / 'rt1.rgba').write_bytes(captures[1])
    (root / 'rz1.rgba').write_bytes(captures[2])
    images = sorted((root / 'images').glob('*_frame*.png'))
    require(images or renderer == 'vulkan' and case['scenario'] == 'Format' and case['arg'] == 0x12,
            'PCSX2 did not export the final merged display')
    (root / 'display-selection.json').write_text(json.dumps(
        dict(image=str(images[-1].relative_to(root)) if images else None,
             reason='last_completed_scheduled_field' if images else 'no_usable_output_target_for_controlled_psgpu24_input',
             renderer=renderer, scheduled_fields=sum((s['fields'] & 255) + (s['fields'] >> 8) for s in steps)), indent=2) + '\n')
    result = saved_pcsx2_scan_observation(args, case, root)
    result['renderer'] = renderer
    return result


def saved_pcsx2_raster_observation(args, case, root):
    # Two actual FIFO captures cover canonical color pages 0..2 and the
    # explicit Z observation bank. Never infer unobserved memory from zeros.
    physical = {}
    for n, (base, height) in enumerate(((0, 96), (0x100000, 64))):
        data = (root / f'fifo-{n}.bin').read_bytes()
        require(len(data) == 64 * height * 4, 'Incomplete canonical GS observation')
        for y in range(height):
            for x in range(64):
                physical[reference_address(0, base, x, y)] = struct.unpack_from('<I', data, (y * 64 + x) * 4)[0]
    def read(psm, base, x, y):
        at = reference_address(psm, base, x, y)
        require(at & ~3 in physical, 'GS oracle addresses unobserved memory')
        value = physical[at & ~3] >> ((at & 3) * 8)
        return value & (0xffff if psm in (2, 10, 0x32, 0x3a) else 0xffffffff)
    def color(x, y):
        return read(case['color_psm'], 0, x, y)
    def pixel(x, y):
        return color(x, y), read(case['psm'], 0x100000, x, y)
    result = compare_suite(case, pixel)
    pcsx2_raster_difference(case, pixel, result)
    alias = raster_alias_observation(case, color)
    if alias is not None:
        result['alias_memory'] = alias
        result['passed'] &= alias['passed']
    result['observation'] = 'canonical_memory_via_two_actual_GSreadFIFO_returns_after_original_input'
    result['artifact_directory'] = str(root.resolve().relative_to(args.output_dir.resolve()))
    return result


def pcsx2_raster_case(args, case, stream, root):
    root = root.resolve()
    root.mkdir(parents=True, exist_ok=True)
    reads = [dict(name='color-pages', base=0, pitch=64, width=64, height=96, psm=0, bytes=24576),
             dict(name='observed-depth-pages', base=0x100000, pitch=64, width=64, height=64, psm=0, bytes=16384)]
    dump = root / (case['name'] + '.gs')
    pcsx2_dump(dump, stream, color_psm=case['color_psm'], field_sequence=(0,), observation_reads=reads)
    for read in reads:
        (root / (read['name'] + '.diagnostic.gif')).write_bytes(pcsx2_read_packet(read))
    (root / 'diagnostic-reads.json').write_text(json.dumps(reads, indent=2) + '\n')
    command = [str(args.pcsx2_gsrunner.resolve()), '-surfaceless', '-renderer', 'sw', '-swthreads', '0',
               '-loop', '1', '-dump', 'rt', '-dump', 'z', '-dump', 'a',
               '-dumpdir', str(root / 'images'), '-logfile', str(root / 'emulog.txt'), str(dump)]
    pcsx2_fifo_capture(command, root, reference_environment(args.output_dir / 'pcsx2-state'), expected_captures=2)
    return saved_pcsx2_raster_observation(args, case, root)


def pcsx2_case(args, case, stream, root, scan_steps=None):
    if case['kind'] == 'Raster':
        return pcsx2_raster_case(args, case, stream, root)
    if case['kind'] == 'Scan':
        require(scan_steps is not None, 'Display replay requires the guest-published schedule')
        result = pcsx2_scan_case(args, case, stream, root, scan_steps)
        result['secondary_hardware_vulkan'] = pcsx2_scan_case(
            args, case, stream, root / 'hardware-vulkan', scan_steps, renderer='vulkan')
        return result
    root = root.resolve()
    root.mkdir(parents=True, exist_ok=True)
    dump = root / (case['name'] + '.gs')
    expected_fifo = fifo_expected(case)
    pcsx2_dump(dump, stream, color_psm=case['color_psm'], read_qwc=24 if expected_fifo else 0)
    command = [str(args.pcsx2_gsrunner.resolve()), '-surfaceless', '-renderer', 'sw', '-swthreads', '0',
               '-loop', '1', '-dump', 'rt', '-dump', 'z', '-dump', 'a',
               '-dumpdir', str(root / 'images'), '-logfile', str(root / 'emulog.txt'), str(dump)]
    env = reference_environment(args.output_dir / 'pcsx2-state')
    captures = None
    if expected_fifo is not None:
        captures = pcsx2_fifo_capture(command, root, env)
    else:
        pcsx2_fifo_capture(command, root, env, expected_captures=0)
    selections = {}
    def surface(kind):
        files = sorted(p for p in (root / 'images').rglob(f'*_{kind}_*.png') if not p.stem.endswith('_alpha'))
        require(files, f'PCSX2 did not export {kind}')
        # SW draw dumps use the current draw's bounding extent. The last
        # deferred draw can be a tiny point/line batch, while our explicit
        # outside-oracle strip has already exported the complete identical
        # preceding frame. Select an actual complete observation, never pad
        # an incomplete image with inferred/initial memory.
        skipped = []
        for image in reversed(files):
            w, h, rgb = read_png(image)
            if w >= 64 and h >= 64:
                break
            skipped.append({'image': str(image.relative_to(root)), 'width': w, 'height': h})
        else:
            raise RuntimeError(f'PCSX2 did not export a complete {kind} surface')
        aw, ah, alpha = read_png(image.with_name(image.stem + '_alpha.png'))
        require(w >= 64 and h >= 64 and (aw, ah) == (w, h), 'Incomplete PCSX2 surface')
        selections[kind] = {'image': str(image.relative_to(root)), 'width': w, 'height': h,
                            'skipped_partial_tail': skipped,
                            'reason': 'last_complete_observation_from_four_identical_input_frames'}
        output = bytearray()
        for y in range(64):
            for x in range(64):
                at = (y * w + x) * 4
                output += rgb[at:at + 3] + bytes([alpha[at]])
        (root / (kind + '.rgba')).write_bytes(output)
        return output
    color, depth = surface('rt1'), surface('rz1')
    (root / 'surface-selection.json').write_text(json.dumps(selections, indent=2) + '\n')
    def pixel(x, y):
        at = (y * 64 + x) * 4
        return struct.unpack_from('<I', color, at)[0], struct.unpack_from('<I', depth, at)[0]
    # ReadPixel24 exports 24 bits; its unused high byte is observable only in
    # the raw RAM observations of Play! and ReEmotion.
    cmask = 0xffff if case['color_psm'] in (2, 10, 0x32, 0x3a) else 0xffffff if case['color_psm'] in (1, 0x31) else 0xffffffff
    zmask = 0xffff if case['psm'] in (0x32, 0x3a) else 0xffffff if case['psm'] == 0x31 else 0xffffffff
    result = compare_suite(case, pixel, cmask, zmask)
    pcsx2_mip_difference(case, pixel, result)
    pcsx2_boundary_difference(case, pixel, result)
    if captures is not None:
        result['fifo'] = [compare_fifo(case, data) for data in captures]
        result['passed'] &= all(r['passed'] for r in result['fifo'])
    result['artifact_directory'] = str(root.resolve().relative_to(args.output_dir.resolve()))
    if (expected_fifo is not None and case['source_psm'] == 0x14 and not result['passed']):
        # This fixed revision's PSMT4 ReadImageX lambda omits pb++. Only the
        # first returned byte is defined; never bless the remaining heap bytes
        # or change the literal GS oracle to match them. Verify all pixels and
        # packing through a separately labelled same-bpp T4 -> T4HL copy.
        companion = stream
        blit = (0x200000 // 256) | (2 << 16) | (0x14 << 24) | ((0x300000 // 256) << 32) | (2 << 48) | (0x24 << 56)
        for reg, value in ((0x50, blit), (0x51, 0), (0x52, 128 | (6 << 32)), (0x53, 2),
                           (0x50, (0x300000 // 256) | (2 << 16) | (0x24 << 24)),
                           (0x51, 0), (0x52, 128 | (6 << 32)), (0x53, 1)):
            companion += struct.pack('<QQQQ', 1 | (1 << 15) | (1 << 60), 14, value, reg)
        subroot = root / 't4-via-t4hl'; subroot.mkdir()
        (subroot / 'input.gif').write_bytes(companion)
        subcase = dict(case, name=case['name'] + '_via_t4hl', source_psm=0x24)
        extra = pcsx2_case(args, subcase, companion, subroot)
        result['supplementary_t4_via_t4hl'] = extra
        result['direct_fifo_defined_bytes'] = 1
        result['direct_fifo_uninitialized_bytes'] = 383
        result['documented_reference_difference'] = (
            not result['color_mismatches'] and not result['depth_mismatches'] and
            all(len(data) == 384 and data[0] == 0x22 for data in captures) and extra['passed'])
        result['difference_reason'] = 'pinned_pcsx2_t4_readimage_output_pointer_does_not_advance'
    return result


def pcsx2_mip_difference(case, pixel, result):
    """Keep a fixed reference defect separate from the independent GS oracle."""
    if (result['passed'] or case['kind'] != 'Mip' or
            case['scenario'] != 'Min' or case['arg'] not in (3, 5)):
        return
    # GSRendererSW's xxxxl().xxzz() leaves the packed B/A weights zero at
    # x%4=2/3. Both input alpha values are 128, so only blue exposes it here.
    normal, defective = ((0x807f7f00, 0x80ff7f00) if case['arg'] == 3 else
                         (0x805f8f2f, 0x80bf8f2f))
    if all(pixel(x, y) == (defective if x & 2 else normal, 20)
           for y in range(64) for x in range(64)):
        result['documented_reference_difference'] = True
        result['difference_reason'] = 'pinned_pcsx2_fixed_trilinear_SIMD_weight_shuffle'


def pcsx2_raster_difference(case, pixel, result):
    if result['passed'] or case['scenario'] != 'Shared' or case['arg'] not in (0, 9):
        return
    # GSDrawScanline::DrawRect explicitly declares overlap undefined. Its solid
    # rectangle shortcut writes the complete Z plane before the complete color
    # plane. Ordinary depth-tested scanlines instead match our ordered literals.
    psm = case['color_psm']
    height = 64 if psm == 2 else 32
    initial = 0xab00000a if psm == 1 else 10
    color = (0x00446688 if case['arg'] == 9 else 0xab446688 if psm == 1 else
             0x2191 if psm in (2, 10) else 0x40446688)
    if all(pixel(x, y) == ((color, color) if y < height else (initial, initial))
           for y in range(64) for x in range(64)):
        result['documented_reference_difference'] = True
        result['difference_reason'] = 'pinned_pcsx2_solid_rectangle_writes_whole_depth_then_color_planes_overlap_undefined'


def pcsx2_boundary_difference(case, pixel, result):
    if result['passed'] or case['kind'] != 'Boundary':
        return
    observations = {'region_clamp_low_beyond_tw': 0x80000303,
                    'region_mip_clamp_low': 0x80100101,
                    'region_mip_clamp_high': 0x80100101,
                    'region_contexts': 0x80000303}
    if case['name'] not in observations:
        return
    if all(pixel(x, y) == (0x80000606 if case['scenario'] == 'Context' and x >= 32
                          else observations[case['name']], 20)
           for y in range(64) for x in range(64)):
        result['documented_reference_difference'] = True
        result['difference_reason'] = 'pinned_pcsx2_region_clamp_limits_bounds_to_optimized_texture_size'


def existing_pcsx2_observation(args, case, root, hardware_root=None):
    configuration = pcsx2_software_config(root)
    if case['kind'] == 'Raster':
        result = saved_pcsx2_raster_observation(args, case, root)
        result['renderer_configuration'] = configuration
        return result
    if case['kind'] == 'Scan':
        result = saved_pcsx2_scan_observation(args, case, root)
        result['secondary_hardware_vulkan'] = saved_pcsx2_scan_observation(
            args, case, hardware_root if hardware_root is not None else root / 'hardware-vulkan')
        result['renderer_configuration'] = configuration
        return result
    color, depth = (root / 'rt1.rgba').read_bytes(), (root / 'rz1.rgba').read_bytes()
    require(len(color) == len(depth) == 16384, 'Incomplete saved PCSX2 surfaces')
    def pixel(x, y):
        at = (y * 64 + x) * 4
        return struct.unpack_from('<I', color, at)[0], struct.unpack_from('<I', depth, at)[0]
    cmask = 0xffff if case['color_psm'] in (2, 10, 0x32, 0x3a) else 0xffffff if case['color_psm'] in (1, 0x31) else 0xffffffff
    zmask = 0xffff if case['psm'] in (0x32, 0x3a) else 0xffffff if case['psm'] == 0x31 else 0xffffffff
    result = compare_suite(case, pixel, cmask, zmask)
    pcsx2_mip_difference(case, pixel, result)
    pcsx2_boundary_difference(case, pixel, result)
    result['artifact_directory'] = str(root.resolve().relative_to(args.output_dir.resolve()))
    if fifo_expected(case) is not None:
        captures = [(root / f'fifo-{i}.bin').read_bytes() for i in range(4)]
        result['fifo'] = [compare_fifo(case, data) for data in captures]
        result['passed'] &= all(r['passed'] for r in result['fifo'])
        if case['source_psm'] == 0x14 and not result['passed']:
            companion = existing_pcsx2_observation(args, dict(case, source_psm=0x24), root / 't4-via-t4hl')
            result['supplementary_t4_via_t4hl'] = companion
            result['direct_fifo_defined_bytes'] = 1
            result['direct_fifo_uninitialized_bytes'] = 383
            result['documented_reference_difference'] = (not result['color_mismatches'] and
                not result['depth_mismatches'] and all(data[0] == 0x22 for data in captures) and companion['passed'])
            result['difference_reason'] = 'pinned_pcsx2_t4_readimage_output_pointer_does_not_advance'
    result['renderer_configuration'] = configuration
    return result


def read_scan_schedule(client, symbols, size):
    count = struct.unpack('<I', client.memory_read(symbols['gs_reference_step_count'], 4))[0]
    require(0 < count <= 3, 'Invalid guest-published display step count')
    data = client.memory_read(symbols['gs_reference_steps'], count * 128)
    result, at = [], 0
    for n in range(count):
        end, fields, *registers = struct.unpack_from('<II15Q', data, n * 128)
        require(at <= end < size and end % 16 == 0 and fields & 255 in (1, 2) and
                fields >> 8 in (0, 1, 2) and
                (not fields >> 8 or n == 0 and registers[2] & 1),
                'Invalid guest-published display schedule')
        result.append(dict(end_bytes=end, fields=fields, private=registers))
        at = end
    return result


def reemotion_case_observation(args, case, engine):
    root = args.reemotion_artifacts / engine
    memory = (root / (case['name'] + '.ram.bin')).read_bytes()
    require(len(memory) == 4194304, 'Incomplete ReEmotion RAM')
    result = compare_suite(case, lambda x, y: ram_pixel(case, memory, x, y))
    alias = raster_alias_observation(case, lambda x, y: ram_pixel(case, memory, x, y)[0])
    if alias is not None:
        result['alias_memory'] = alias
        result['passed'] &= alias['passed']
    if fifo_expected(case) is not None:
        result['fifo'] = compare_fifo(case, (root / (case['name'] + '.fifo.bin')).read_bytes())
        result['passed'] &= result['fifo']['passed']
    if case['kind'] == 'Scan':
        metadata = json.loads((root / (case['name'] + '.display.json')).read_text())
        result['display'] = compare_scan_image(case, metadata['width'], metadata['height'],
                                               (root / (case['name'] + '.display.rgba')).read_bytes())
        result['passed'] &= result['display']['passed']
        alias = scan_alias_observation(case, memory)
        if alias is not None:
            result['alias_memory'] = alias
            result['passed'] &= alias['passed']
    return result


def read_play_log(client, offset=0):
    """Read one bounded channel interval, including the actual EOF offset."""
    output = bytearray()
    while True:
        response = client.logs_read(channel='stdout', offset=offset, size=262144)
        data = base64.b64decode(response['data'], validate=True)
        next_offset = int(response['next_offset'], 16)
        require(next_offset == offset + len(data), 'Nonsequential Play! log response')
        require(len(output) + len(data) <= 1048576, 'Controlled Play! serial output exceeds its bound')
        output += data
        offset = next_offset
        if not data:
            return bytes(output), offset


def run_suite(args):
    elf = args.elf.resolve(strict=True)
    data, entry, segments, symbols, assembly = inspect_elf(elf)
    for name in ('gs_case_complete', 'gs_reference_case', 'gs_reference_bytes', 'gs_reference_stream',
                 'gs_reference_step_count', 'gs_reference_steps'):
        require(name in symbols, 'Missing symbol: ' + name)
    require(args.headless and args.pcsx2_gsrunner, 'Suite requires --headless and --pcsx2-gsrunner')
    pcsx2_source = Path(__file__).resolve().parents[2] / 'pcsx2'
    revision = subprocess.check_output(['git', '-C', str(pcsx2_source), 'rev-parse', 'HEAD'], text=True).strip()
    require(revision == PCSX2_REVISION, 'PCSX2 dump adapter requires the inspected revision')
    spec = importlib.util.spec_from_file_location('playdebug', args.client.resolve(strict=True))
    module = importlib.util.module_from_spec(spec); sys.modules[spec.name] = module; spec.loader.exec_module(module)
    binary = shutil.which(args.play)
    require(binary, 'Play! executable not found')
    root = args.output_dir.resolve(); root.mkdir(parents=True, exist_ok=True)
    previous = None
    if args.resume_reference:
        previous = json.loads((root / 'report.json').read_text())
        require(not previous.get('reference_execution_completed') or
                not previous.get('serial_matches_reviewed_play_observation'),
                'Use --compare-existing for a completed capture with valid serial data')
        require(previous['elf_sha256'] == hashlib.sha256(data).hexdigest() and
                previous['pcsx2_revision'] == revision and
                previous['pcsx2_binary_sha256'] == hashlib.sha256(args.pcsx2_gsrunner.read_bytes()).hexdigest() and
                previous['play_binary_sha256'] == hashlib.sha256(Path(binary).read_bytes()).hexdigest(),
                'Resume requires identical ELF and emulator binaries/revisions')
        require([c['name'] for c in previous['cases']] ==
                [c['name'] for c in suite_cases()[:len(previous['cases'])]], 'Invalid completed capture prefix')
        attempts = root / 'previous-attempts'; attempts.mkdir(exist_ok=True)
        archive = attempts / str(len(list(attempts.iterdir()))); archive.mkdir()
        for filename in ('report.json', 'capture-tool-source.txt', 'runtime.log', 'serial.txt'):
            if (root / filename).exists(): shutil.copyfile(root / filename, archive / filename)
        # Portable Play! appends these channels across launches. Preserve the
        # complete old files, then let this launch create its own channels.
        for filename in ('ps2_stdout.txt', 'ps2_stderr.txt'):
            channel = root / 'Play Data Files' / filename
            if channel.exists(): channel.rename(archive / filename)
    else:
        require(not (root / 'report.json').exists(), 'Use a new evidence directory or --resume-reference')
    (root / 'portable.txt').touch()
    env = reference_environment(root / 'play-state')
    env['QT_QPA_PLATFORM'] = 'play-headless-no-platform'
    version = subprocess.check_output([binary, '--headless', '--version'], env=env, text=True).strip()
    (root / 'disassembly.txt').write_text(assembly)
    (root / 'capture-tool-source.txt').write_bytes(Path(__file__).read_bytes())
    report = {'passed': False, 'play_version': version, 'pcsx2_revision': revision,
              'comparison_tool_sha256': hashlib.sha256(Path(__file__).read_bytes()).hexdigest(),
              'capture_tool_sha256': hashlib.sha256(Path(__file__).read_bytes()).hexdigest(),
              'play_source_revision': subprocess.check_output(
                  ['git', '-C', str(pcsx2_source.parent / 'Play-'), 'rev-parse', 'HEAD'], text=True).strip(),
              'play_binary_sha256': hashlib.sha256(Path(binary).read_bytes()).hexdigest(),
              'elf_sha256': hashlib.sha256(data).hexdigest(),
              'pcsx2_binary_sha256': hashlib.sha256(args.pcsx2_gsrunner.read_bytes()).hexdigest(),
              'pcsx2_renderer': 'explicit software GS, surfaceless Vulkan device', 'cases': []}
    cached = {c['name']: c for c in previous['cases']} if previous else {}
    if previous:
        report['resumed_completed_pcsx2_cases'] = list(cached)
        report['previous_capture_tool_sha256'] = previous['capture_tool_sha256']
    command = [str(Path(binary).resolve()), '--headless', '--remote-debug', f'127.0.0.1:{args.port}', '--elf', str(elf)]
    with (root / 'runtime.log').open('wb') as log:
        process = subprocess.Popen(command, cwd=root, env=env, stdout=log, stderr=subprocess.STDOUT)
        try:
            deadline = time.monotonic() + 25
            while True:
                require(process.poll() is None, 'Play! exited; inspect runtime.log')
                try:
                    client = module.Client(port=args.port, timeout=30); break
                except ConnectionRefusedError:
                    require(time.monotonic() < deadline, 'Play! debugger did not start'); time.sleep(.1)
            with client:
                require(int(client.elf_header()['entry'], 16) == entry, 'Wrong ELF entry')
                prefix, serial_start = read_play_log(client)
                (root / 'serial.before-run.txt').write_bytes(prefix)
                report['play_serial_start_offset'] = serial_start
                for address, payload in segments:
                    require(client.memory_read(address, len(payload)) == payload, 'Loaded ELF bytes differ')
                client.breakpoints_add(cpu='ee', address=hex(symbols['gs_case_complete']))
                client.breakpoints_add(cpu='ee', address=hex(symbols['serial_done']))
                fifo_data = {}
                for index, case in enumerate(suite_cases()):
                    directory = root / case['name']
                    if directory.exists() and case['name'] not in cached:
                        require(previous is not None, 'Unexpected existing incomplete case directory')
                        directory.rename(archive / case['name'])
                    directory.mkdir(exist_ok=True)
                    client.resume()
                    stopped = client.wait_event('stopped', timeout=45, predicate=lambda e: e['data'].get('reason') == 'breakpoint')
                    require(int(stopped['data']['stopped_pc'], 16) == symbols['gs_case_complete'], 'Wrong GS checkpoint')
                    actual_index = struct.unpack('<I', client.memory_read(symbols['gs_reference_case'], 4))[0]
                    size = struct.unpack('<I', client.memory_read(symbols['gs_reference_bytes'], 4))[0]
                    require(actual_index == index and 0 < size <= 65536 and size % 16 == 0, 'Invalid reference stream')
                    (directory / 'checkpoint.json').write_text(json.dumps(
                        {'stopped': stopped, 'ee_registers': client.registers('ee')}, indent=2) + '\n')
                    stream = client.memory_read(symbols['gs_reference_stream'], size)
                    if case['name'] in cached:
                        require((directory / 'input.gif').read_bytes() == stream,
                                'Resumed guest GIF differs from the completed reference observation')
                    (directory / 'input.gif').write_bytes(stream)
                    scan_steps = read_scan_schedule(client, symbols, size) if case['kind'] == 'Scan' else None
                    if scan_steps is not None:
                        (directory / 'input-schedule.json').write_text(json.dumps(scan_steps, indent=2) + '\n')
                    state = json.loads(client.gs_dump(directory / 'play-gs.json'))
                    ram = base64.b64decode(state['ram']['data'], validate=True)
                    require(len(ram) == 4194304, 'Incomplete Play! GS RAM')
                    (directory / 'play.ram.bin').write_bytes(ram)
                    try:
                        client.screenshot(directory / 'play.png')
                        display_observation = dict(available=True, reader='Play! debugger composition of Vulkan GS memory')
                    except module.DebugError as error:
                        known_empty = (case['kind'] == 'Scan' and
                            (case['scenario'] == 'Enable' and case['arg'] == 0 or
                             case['scenario'] == 'BgPal' or
                             case['scenario'] == 'Format' and case['arg'] == 0x12))
                        if error.code != 'NO_IMAGE' or not known_empty: raise
                        display_observation = dict(available=False, code=error.code, message=error.message,
                                                   reader='Play! debugger composition of Vulkan GS memory')
                    (directory / 'play-display-observation.json').write_text(json.dumps(display_observation, indent=2) + '\n')
                    fifo = None
                    if fifo_expected(case) is not None:
                        fifo = client.memory_read(symbols['gs_reference_readback'], 384)
                        (directory / 'play.fifo.bin').write_bytes(fifo)
                        fifo_data[case['name']] = fifo
                    play = play_case_observation(case, ram, fifo, directory / 'play.png')
                    known = play['documented_reference_difference']
                    pcsx2 = (existing_pcsx2_observation(args, case, directory / 'pcsx2')
                             if case['name'] in cached else
                             pcsx2_case(args, case, stream, directory / 'pcsx2', scan_steps))
                    local = {}
                    if args.reemotion_artifacts:
                        for engine in ('gs-auto', 'gs-interpreter'):
                            local[engine] = reemotion_case_observation(args, case, engine)
                    item = {'name': case['name'], 'play': play, 'pcsx2': pcsx2, 'reemotion': local}
                    item['passed'] = (play['passed'] or known) and pcsx2_observation_accepted(pcsx2) and all(r['passed'] for r in local.values())
                    report['cases'].append(item)
                    (directory / 'report.json').write_text(json.dumps(item, indent=2) + '\n')
                    (root / 'report.json').write_text(json.dumps(report, indent=2) + '\n')
                    print(case['name'], 'Play=' + ('match' if play['passed'] else 'documented difference' if known else 'FAIL'),
                          'PCSX2=' + str(pcsx2['passed']),
                          'ReEmotion=' + (str(all(r['passed'] for r in local.values())) if local else 'not compared'), flush=True)
                client.resume()
                client.wait_event('stopped', timeout=45, predicate=lambda e: int(e['data'].get('stopped_pc', '0'), 16) == symbols['serial_done'])
                regs = client.registers('ee')
                report['play_guest_exit_code'] = int(regs['gpr.V0'], 16)
                require(int(regs['gpr.SP'], 16) & 0xffffffff == symbols['serial_stack_end'], 'Invalid guest stack')
                serial, serial_end = read_play_log(client, serial_start)
                report['play_serial_byte_range'] = dict(begin=serial_start, end=serial_end, bytes=len(serial))
                (root / 'serial.txt').write_bytes(serial)
                expected, exit_code = expected_play_serial(suite_cases(), fifo_data,
                    {item['name']: item['play'] for item in report['cases']})
                report['serial_matches_reviewed_play_observation'] = (expected is not None and
                    serial.replace(b'\r\n', b'\n') == expected and report['play_guest_exit_code'] == exit_code)
                report['reference_execution_completed'] = True
                summarize_suite(report)
                report['passed'] &= report['serial_matches_reviewed_play_observation']
                require(report['passed'], 'Reference differences require review; see per-case reports')
        finally:
            process.terminate()
            try: process.wait(timeout=10)
            except subprocess.TimeoutExpired:
                process.kill(); process.wait(timeout=5)
            report['play_exit_code'] = process.returncode
            report['passed'] = report['passed'] and process.returncode == 0
            (root / 'report.json').write_text(json.dumps(report, indent=2) + '\n')
    require(report['passed'], 'Headless suite teardown failed')
    print(report['status'] + '; literal failures and reviewed differences retained in reports')


def replay_existing_pcsx2(args):
    """Recheck saved controlled GIFs with an attested software-thread count."""
    root = args.output_dir.resolve()
    report_path = root / 'report.json'
    report = json.loads(report_path.read_text())
    require(report.get('reference_execution_completed') and report.get('play_exit_code') == 0 and
            report.get('serial_matches_reviewed_play_observation'), 'Incomplete original Play! capture')
    require(hashlib.sha256(args.elf.read_bytes()).hexdigest() == report['elf_sha256'], 'Replay ELF differs')
    require(hashlib.sha256(args.pcsx2_gsrunner.read_bytes()).hexdigest() == report['pcsx2_binary_sha256'],
            'Replay PCSX2 binary differs')
    source = Path(__file__).resolve().parents[2] / 'pcsx2'
    require(subprocess.check_output(['git', '-C', str(source), 'rev-parse', 'HEAD'], text=True).strip() == PCSX2_REVISION,
            'Replay PCSX2 revision differs')
    cases = suite_cases()
    require([c['name'] for c in cases] == [c['name'] for c in report['cases']], 'Replay case catalogue differs')
    state_path = root / 'software-thread-replay.json'
    if state_path.exists():
        state = json.loads(state_path.read_text())
        require(not state.get('completed'), 'Software replay is complete; use --compare-existing')
        require(state['elf_sha256'] == report['elf_sha256'] and
                state['pcsx2_binary_sha256'] == report['pcsx2_binary_sha256'], 'Replay identities differ')
        require(state['completed_cases'] == [c['name'] for c in cases[:len(state['completed_cases'])]],
                'Invalid completed replay prefix')
    else:
        shutil.copyfile(report_path, root / 'report-before-software-thread-audit.json')
        state = dict(completed=False, elf_sha256=report['elf_sha256'],
                     pcsx2_binary_sha256=report['pcsx2_binary_sha256'], completed_cases=[],
                     tool_sha256=hashlib.sha256(Path(__file__).read_bytes()).hexdigest(),
                     reason='fixed_swthreads_option_writes_wrong_key_actual_extrathreads_override_required')
        (root / 'software-thread-replay-tool-source.txt').write_bytes(Path(__file__).read_bytes())
        state_path.write_text(json.dumps(state, indent=2) + '\n')
    for index in range(len(state['completed_cases']), len(cases)):
        case, item = cases[index], report['cases'][index]
        directory = root / case['name']
        stream = (directory / 'input.gif').read_bytes()
        old = root / item['pcsx2'].get('artifact_directory', case['name'] + '/pcsx2')
        destination = directory / 'pcsx2-single-thread'
        if destination.exists():
            previous = directory / 'incomplete-software-replays'; previous.mkdir(exist_ok=True)
            destination.rename(previous / str(len(list(previous.iterdir()))))
        if case['kind'] == 'Scan':
            steps = json.loads((old / 'input-schedule.json').read_text())
            result = pcsx2_scan_case(args, case, stream, destination, steps, renderer='sw')
            secondary = root / item['pcsx2']['secondary_hardware_vulkan']['artifact_directory']
            result['secondary_hardware_vulkan'] = saved_pcsx2_scan_observation(args, case, secondary)
            result['secondary_hardware_observation_reused'] = True
        else:
            result = pcsx2_case(args, case, stream, destination)
        result['renderer_configuration'] = pcsx2_software_config(destination)
        result['original_input_sha256'] = hashlib.sha256(stream).hexdigest()
        original_report = directory / 'report-before-software-thread-audit.json'
        if not original_report.exists(): shutil.copyfile(directory / 'report.json', original_report)
        item['pcsx2'] = result
        item['passed'] = ((item['play']['passed'] or item['play'].get('documented_reference_difference', False)) and
                          pcsx2_observation_accepted(result) and all(r['passed'] for r in item['reemotion'].values()))
        (directory / 'report.json').write_text(json.dumps(item, indent=2) + '\n')
        state['completed_cases'].append(case['name'])
        state_path.write_text(json.dumps(state, indent=2) + '\n')
        report['software_thread_audit'] = dict(completed=False, verified_cases=len(state['completed_cases']),
                                              threads=0, ini_key='EmuCore/GS/extrathreads')
        report_path.write_text(json.dumps(report, indent=2) + '\n')
        print(case['name'], 'PCSX2 actual software threads=0', 'literal=' + str(result['passed']), flush=True)
    state['completed'] = True
    state_path.write_text(json.dumps(state, indent=2) + '\n')
    report['software_thread_audit']['completed'] = True
    summarize_suite(report)
    report_path.write_text(json.dumps(report, indent=2) + '\n')
    require(report['passed'], 'Single-thread replay captured completely; reference differences still require review')


def compare_existing_suite(args):
    require(args.reemotion_artifacts, '--compare-existing requires --reemotion-artifacts')
    report_path = args.output_dir / 'report.json'
    report = json.loads(report_path.read_text())
    (args.output_dir / 'comparison-tool-source.txt').write_bytes(Path(__file__).read_bytes())
    require(report.get('reference_execution_completed') and report.get('play_exit_code') == 0,
            'Reference execution did not complete')
    metadata = json.loads((args.reemotion_artifacts / 'gs-input.json').read_text())
    require(metadata['elf_sha256'] == report['elf_sha256'], 'ReEmotion/reference ELF inputs differ')
    cases = suite_cases()
    require([c['name'] for c in report['cases']] == [c['name'] for c in cases], 'Reference case catalogue differs')
    report.setdefault('capture_tool_sha256', report['comparison_tool_sha256'])
    report['reemotion_execution'] = {}
    for engine in ('gs-auto', 'gs-interpreter'):
        execution = json.loads((args.reemotion_artifacts / engine / 'execution.json').read_text())
        automatic = engine == 'gs-auto'
        require(execution['checked_cases'] == len(cases) and execution['exit_code'] == 0,
                'Incomplete ReEmotion execution')
        require((execution['ee_native_entries'] > 0) == automatic and
                execution['used_interpreter'] == (not automatic),
                'ReEmotion engine coverage differs')
        serial = (args.reemotion_artifacts / engine / 'serial.txt').read_bytes()
        expected = (Path(__file__).resolve().parents[1] / 'tests/homebrew/homebrew-gs/expected.txt').read_bytes()
        require(serial.replace(b'\r\n', b'\n') == expected, 'ReEmotion literal serial output differs')
        report['reemotion_execution'][engine] = execution
    report['reemotion_package_sha256'] = hashlib.sha256(
        (args.reemotion_artifacts / 'gs.host.elf').read_bytes()).hexdigest()
    for case, item in zip(cases, report['cases']):
        play_ram = (args.output_dir / case['name'] / 'play.ram.bin').read_bytes()
        require(len(play_ram) == 4194304, 'Incomplete Play! RAM')
        fifo_path = args.output_dir / case['name'] / 'play.fifo.bin'
        item['play'] = play_case_observation(case, play_ram,
            fifo_path.read_bytes() if fifo_expected(case) is not None else None,
            args.output_dir / case['name'] / 'play.png')
        saved = item['pcsx2'].get('artifact_directory', case['name'] + '/pcsx2')
        hardware = item['pcsx2'].get('secondary_hardware_vulkan', {}).get('artifact_directory')
        item['pcsx2'] = existing_pcsx2_observation(
            args, case, args.output_dir / saved,
            args.output_dir / hardware if hardware else None)
        item['reemotion'] = {}
        for engine in ('gs-auto', 'gs-interpreter'):
            item['reemotion'][engine] = reemotion_case_observation(args, case, engine)
        item['passed'] = (item['play']['passed'] or item['play']['documented_reference_difference']) and pcsx2_observation_accepted(item['pcsx2']) and all(r['passed'] for r in item['reemotion'].values())
        (args.output_dir / case['name'] / 'report.json').write_text(json.dumps(item, indent=2) + '\n')
    summarize_suite(report)
    fifos = {case['name']: (args.output_dir / case['name'] / 'play.fifo.bin').read_bytes()
             for case in cases if fifo_expected(case) is not None}
    expected, exit_code = expected_play_serial(cases, fifos,
        {item['name']: item['play'] for item in report['cases']})
    serial = (args.output_dir / 'serial.txt').read_bytes().replace(b'\r\n', b'\n')
    report['serial_matches_reviewed_play_observation'] = (expected is not None and serial == expected and
                                                        report.get('play_guest_exit_code', 0) == exit_code)
    report['passed'] &= report['serial_matches_reviewed_play_observation']
    report['comparison_tool_sha256'] = hashlib.sha256(Path(__file__).read_bytes()).hexdigest()
    report_path.write_text(json.dumps(report, indent=2) + '\n')
    require(report['passed'], 'GS comparison differs; see reports')
    print('PASS ReEmotion auto/interpreter literal checks; PCSX2 exact matches: '
          f"{sum(c['pcsx2']['passed'] for c in report['cases'])}/{len(cases)}, documented gaps: {len(report['documented_pcsx2_differences'])}; "
          f"Play! exact matches: {sum(c['play']['passed'] for c in report['cases'])}/{len(cases)}, "
          f"documented differences: {len(report['documented_play_differences'])}; identical ELF hash")


def pixel_offset(x, y, depth=False):
    # GS manual v6.0 section8.3.1: PSMCT32/PSMZ32 page/block/column order.
    page = x // 64 + y // 32 * (WIDTH // 64)
    bx, by = x // 8 % 8, y // 8 % 4
    block = ((bx & 1) | ((by & 1) << 1) | ((bx & 2) << 1)
             | ((by & 2) << 2) | ((bx & 4) << 2))
    if depth:
        block ^= 24
    word = (x & 1) | ((y & 1) << 1) | ((x & 6) << 1)
    return page * 8192 + block * 256 + (y // 2 % 4) * 64 + word * 4


def expected_tile(mode):
    layers = 140 if mode == 0 else 70
    output = []
    for y in range(64):
        for x in range(64):
            dst = [17, 53, 97, 128]
            for layer in range(layers):
                if mode == 3 and (dst[3] >> 7) != (layer & 1):
                    continue
                if mode == 0:
                    src = [(layer * n) & 255 for n in (13, 29, 47)] + [64]
                else:
                    sx, sy = (x + layer * 3) & 63, (y + layer * 5) & 63
                    extra = layer if mode >= 2 else 0
                    src = [(sx * 13 + sy * 7 + extra * 13) & 255,
                           (sx * 3 + sy * 17 + extra * 29) & 255,
                           ((sx ^ sy) * 11 + extra * 47) & 255,
                           (((64 if layer & 1 else 192) ^ (((x ^ y) & 1) * 128))
                            if mode >= 2 else 64)]
                result = [max(0, min(255, ((src[i] - dst[i]) * src[3]) // 128
                                    + dst[i])) for i in range(3)] + [src[3]]
                if mode == 3:
                    result = [(a & (255 ^ m)) | (b & m)
                              for a, b, m in zip(result, dst, (15, 240, 85, 0))]
                dst = result
            output.append(bytes(dst))
    return output


def verify_ram(snapshot, mode, output):
    ram = snapshot["ram"]
    require(ram["size"] == 4194304 and ram["encoding"] == "base64",
            "Unexpected GS RAM encoding")
    data = base64.b64decode(ram["data"], validate=True)
    require(len(data) == 4194304, "Incomplete GS RAM")
    tile = expected_tile(mode)
    errors, max_error, depth_errors = [], 0, 0
    rgba = bytearray(WIDTH * HEIGHT * 4)
    mismatch_count = 0
    for y in range(HEIGHT):
        for x in range(WIDTH):
            offset = pixel_offset(x, y)
            actual = data[offset:offset + 4]
            expected = tile[(y % 64) * 64 + x % 64]
            error = max(abs(a - b) for a, b in zip(actual, expected))
            max_error = max(max_error, error)
            if error:
                mismatch_count += 1
                if len(errors) < 8:
                    errors.append({"x": x, "y": y, "actual": list(actual),
                                   "expected": list(expected)})
            depth = struct.unpack_from("<I", data,
                                       DEPTH_BASE + pixel_offset(x, y, True))[0]
            depth_errors += depth != 0x80000000
            rgba[(y * WIDTH + x) * 4:(y * WIDTH + x + 1) * 4] = actual
    (output / "framebuffer.rgba").write_bytes(rgba)
    return {"verified_pixels": WIDTH * HEIGHT, "color_mismatches": mismatch_count,
            "max_channel_error": max_error, "first_mismatches": errors,
            "depth_mismatches": depth_errors,
            "rgba_sha256": hashlib.sha256(rgba).hexdigest(),
            "passed": mismatch_count == 0 and depth_errors == 0}


def stats(values):
    ordered = sorted(values)
    return {"min": min(values), "mean": statistics.mean(values),
            "p50": statistics.median(values),
            "p95": ordered[(95 * len(ordered) + 99) // 100 - 1],
            "max": max(values), "samples": values}


def run(args):
    elf = args.elf.resolve(strict=True)
    data, entry, segments, symbols, assembly = inspect_elf(elf)
    for name in ("gs_ready", "gs_complete", "gs_control", "gs_ticks", "gs_packet"):
        require(name in symbols, "Missing symbol: " + name)
    spec = importlib.util.spec_from_file_location("playdebug", args.client.resolve(strict=True))
    module = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = module
    spec.loader.exec_module(module)
    binary = shutil.which(args.play)
    require(binary is not None, "Play! was not found")
    binary = str(Path(binary).resolve())
    output = args.output_dir.resolve()
    output.mkdir(parents=True, exist_ok=True)
    require(not (output / "report.json").exists(), "Use a new evidence directory")
    (output / "portable.txt").touch()
    config_dir = output / "Play Data Files"
    config_dir.mkdir(exist_ok=True)
    root = ET.Element("Config")
    for name, kind, value in [
            ("video.gshandler", "integer", "1"),
            ("ps2.limitframerate", "boolean", "true"),
            ("ui.showexitconfirmation", "boolean", "false"),
            ("ui.allowbackgroundrun", "boolean", "true")]:
        ET.SubElement(root, "Preference", Name=name, Type=kind, Value=value)
    ET.ElementTree(root).write(config_dir / "config.xml", encoding="utf-8")
    env = dict(os.environ, QT_QPA_PLATFORM="xcb", XDG_CONFIG_HOME=str(output))
    version = subprocess.check_output([binary, "--version"], env=env,
                                     text=True, timeout=10).strip()
    (output / "disassembly.txt").write_text(assembly, encoding="utf-8")
    with socket.socket() as probe:
        probe.bind(("127.0.0.1", args.port))
    report = {"reference": version, "elf_sha256": hashlib.sha256(data).hexdigest(),
              "frame_limiter_enabled": True, "cases": [], "passed": False,
              "timing_scope": "Guest Count deltas and host whole-VM elapsed time; not GPU timestamps or physical GS timing"}
    with (output / "runtime.log").open("wb") as log:
        process = subprocess.Popen([binary, "--remote-debug", f"127.0.0.1:{args.port}",
                                    "--elf", str(elf)], cwd=output, env=env,
                                   stdout=log, stderr=subprocess.STDOUT)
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
                before = client.status()
                require(before["program"] == elf.name, "Wrong guest program")
                require(client.hello["renderer"] == "vulkan", "Vulkan is not active")
                require(int(client.elf_header()["entry"], 16) == entry, "Wrong entry")
                report["hello"] = client.hello
                for address, payload in segments:
                    for offset in range(0, len(payload), 65536):
                        chunk = payload[offset:offset + 65536]
                        require(client.memory_read(address + offset, len(chunk)) == chunk,
                                "Loaded ELF bytes differ")
                for name in ("gs_ready", "gs_complete", "serial_done"):
                    client.breakpoints_add(cpu="ee", address=hex(symbols[name]))

                def stop_at(name):
                    event = client.wait_event("stopped", timeout=60,
                                              predicate=lambda e: e["data"].get("reason") == "breakpoint")
                    require(int(event["data"]["stopped_pc"], 16) == symbols[name],
                            "Unexpected stop: " + json.dumps(event))
                    return event

                def control():
                    return struct.unpack("<8I", client.memory_read(symbols["gs_control"], 32))

                for mode, name in enumerate(NAMES):
                    client.resume()
                    stop_at("gs_ready")
                    fields = control()
                    require(fields[0] == mode and fields[1] == (140 if mode == 0 else 70)
                            and fields[3] == 60 and fields[4] == 0 and fields[6] == 0,
                            "Unexpected guest parameters")
                    case_dir = output / name
                    case_dir.mkdir(exist_ok=True)
                    ready = client.gs_state()
                    (case_dir / "ready-gs-state.json").write_text(json.dumps(ready, indent=2) + "\n")
                    begin = time.monotonic()
                    client.resume()
                    stop_at("gs_complete")
                    host_seconds = time.monotonic() - begin
                    fields = control()
                    require(fields[4] == 60 and fields[6] == 0, "Incomplete guest run")
                    rows = list(struct.iter_unpack("<3I", client.memory_read(symbols["gs_ticks"], 60 * 12)))
                    snapshot_begin = time.monotonic()
                    client.gs_dump(case_dir / "gs-ram.json")
                    snapshot_seconds = time.monotonic() - snapshot_begin
                    snapshot = json.loads((case_dir / "gs-ram.json").read_text())
                    result = verify_ram(snapshot, mode, case_dir)
                    client.screenshot(case_dir / "screen.png")
                    result.update({"case": name, "layers": fields[1], "frames": 60,
                                   "packet_qwords": fields[2], "ticks_per_vblank": fields[5],
                                   "pixels_per_frame": WIDTH * HEIGHT * fields[1],
                                   "host_run_seconds": host_seconds,
                                   "host_workload_frames_per_second": 60 / host_seconds,
                                   "snapshot_download_seconds": snapshot_seconds,
                                   "dma_ticks": stats([r[0] for r in rows]),
                                   "finish_ticks": stats([r[1] for r in rows]),
                                   "vsync_wait_ticks": stats([r[2] for r in rows]),
                                   "draw_ticks": stats([r[0] + r[1] for r in rows])})
                    report["cases"].append(result)
                    (output / "report.json").write_text(json.dumps(report, indent=2) + "\n")
                    print(f"{name}: color errors={result['color_mismatches']} depth errors={result['depth_mismatches']}; "
                          f"Count draw mean={result['draw_ticks']['mean']:.2f}; host workload fps={60 / host_seconds:.2f}", flush=True)
                client.resume()
                stop_at("serial_done")
                registers = client.registers("ee")
                require(int(registers["gpr.V0"], 16) == 0, "Guest failed")
                require(int(registers["gpr.SP"], 16) & 0xffffffff == symbols["serial_stack_end"],
                        "Guest stack was not restored")
                serial = base64.b64decode(client.logs_read(channel="stdout", offset=0,
                                                           size=65536)["data"], validate=True)
                (output / "serial.txt").write_bytes(serial)
                require(serial.endswith(b"GS ceiling COMPLETE\r\n"), "Missing serial completion")
                require(serial.count(b"SAMPLE index=") == 240, "Missing serial samples")
                report["registers"] = registers
                report["passed"] = all(c["passed"] for c in report["cases"])
                (output / "report.json").write_text(json.dumps(report, indent=2) + "\n")
                require(report["passed"], "GS pixel checks failed; inspect report.json")
                print("PASS: Vulkan, four GS cases, 240 serial samples, v0=0 and restored SP")
        finally:
            process.terminate()
            try:
                process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait(timeout=5)


if __name__ == "__main__":
    # A failed reference keeps its input, logs and debugger trace; do not leave
    # multi-gigabyte crash cores in the caller's working directory.
    resource.setrlimit(resource.RLIMIT_CORE, (0, 0))
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--elf", type=Path)
    parser.add_argument("--client", type=Path)
    parser.add_argument("--pcsx2-gsrunner", type=Path)
    parser.add_argument("--pcsx2-self-test", action="store_true")
    parser.add_argument("--suite-depth-stq", "--suite-clut", "--suite-gs", dest="suite_depth_stq", action="store_true")
    parser.add_argument("--benchmark", action="store_true")
    parser.add_argument("--gs-tests", type=Path)
    parser.add_argument("--baseline-gs-tests", type=Path)
    parser.add_argument("--compare-existing", action="store_true")
    parser.add_argument("--replay-existing-pcsx2", action="store_true",
                        help="Replay saved controlled GIF inputs with attested software renderer configuration")
    parser.add_argument("--resume-reference", action="store_true",
                        help="Resume an incomplete controlled capture with identical ELF/emulator identities")
    parser.add_argument("--headless", action="store_true")
    parser.add_argument("--reemotion-artifacts", type=Path)
    parser.add_argument("--play", default="Play")
    parser.add_argument("--output-dir", type=Path, required=True)
    parser.add_argument("--port", type=int, default=28041)
    args = parser.parse_args()
    if args.benchmark:
        require(args.gs_tests, "--benchmark requires --gs-tests")
        benchmark(args)
    elif args.pcsx2_self_test:
        require(args.pcsx2_gsrunner, "--pcsx2-self-test requires --pcsx2-gsrunner")
        pcsx2_self_test(args)
    elif args.replay_existing_pcsx2:
        require(args.elf and args.pcsx2_gsrunner, '--replay-existing-pcsx2 requires --elf and --pcsx2-gsrunner')
        replay_existing_pcsx2(args)
    elif args.compare_existing:
        compare_existing_suite(args)
    elif args.suite_depth_stq:
        require(args.elf and args.client, "--elf and --client are required")
        run_suite(args)
    else:
        require(args.elf and args.client, "--elf and --client are required")
        run(args)

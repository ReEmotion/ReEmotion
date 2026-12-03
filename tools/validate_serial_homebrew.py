#!/usr/bin/env python3
"""Manual emulator homebrew validation, BIOS cycle capture and PCM analysis.

Requires PS2DEV binutils, a working GUI session, and Play!'s external Python
debugger client. Launches and cleans up its own isolated reference process.
Audio modes use existing WAVs or bounded controlled SPU traces without a GUI.
BIOS cycle mode uses the pinned full-system PCSX2, an existing BIOS and GDB.
"""

import argparse
import base64
import hashlib
import importlib.util
import json
import os
import re
from pathlib import Path
import shutil
import socket
import struct
import subprocess
import sys
import time
from xml.sax.saxutils import quoteattr


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def inspect_elf(elf, sdk_media=False):
    data = elf.read_bytes()
    require(len(data) >= 52 and data[:7] == b"\x7fELF\x01\x01\x01",
            "Expected a little-endian ELF32 executable")
    header = struct.unpack_from("<16sHHIIIIIHHHHHH", data)
    require(header[1:4] == (2, 8, 1), "Expected a MIPS ET_EXEC ELF")
    entry, phoff, phsize, phcount = header[4], header[5], header[9], header[10]
    require(phsize == 32, "Unexpected program-header size")
    segments = []
    for index in range(phcount):
        kind, offset, address, _, filesz, memsz, _, _ = struct.unpack_from(
            "<8I", data, phoff + index * phsize)
        if kind == 1:
            require(filesz <= memsz and offset + filesz <= len(data),
                    "Invalid load segment")
            segments.append((address, data[offset:offset + filesz]))
    require(any(address <= entry < address + len(payload)
                for address, payload in segments), "Entry is not file-backed")

    prefix = "mips64r5900el-ps2-elf-"
    undefined = subprocess.check_output([prefix + "nm", "-u", str(elf)], text=True)
    require(not undefined.strip(), "ELF has unresolved symbols: " + undefined)
    listing = subprocess.check_output([prefix + "nm", "-n", str(elf)], text=True)
    symbols = {}
    for line in listing.splitlines():
        fields = line.split()
        if len(fields) == 3:
            symbols[fields[2]] = int(fields[0], 16)
    require(symbols.get("__start") == entry, "Unexpected startup entry")
    assembly = subprocess.check_output([prefix + "objdump", "-d", str(elf)], text=True)
    if sdk_media:
        require(all(name in symbols for name in ('pss_complete', 'pss_stats', 'pss_points', 'pss_point_count')),
                'Missing controlled PSS diagnostic symbols')
        return data, entry, segments, symbols, assembly
    require("serial_done" in symbols and "serial_exit" in symbols and "serial_stack_end" in symbols,
            "Missing serial completion/exit/stack symbols")
    require(symbols["serial_stack_end"] % 16 == 0, "Stack is not 16-byte aligned")
    # Stop before this call to inspect v0/SP. This reference harness does not
    # validate the kernel's non-returning exit lifecycle.
    exit_word = next((struct.unpack_from("<I", payload, symbols["serial_exit"] - address)[0]
                      for address, payload in segments
                      if address <= symbols["serial_exit"] <= address + len(payload) - 4), None)
    require(exit_word == 0x0000000c, "Expected KExit syscall with code20 zero")
    return data, entry, segments, symbols, assembly


def validate(args):
    elf = args.elf.resolve(strict=True)
    data, entry, segments, symbols, assembly = inspect_elf(elf, args.pss)
    expected = (args.expected_output.read_bytes().replace(b"\r\n", b"\n").replace(b"\n", b"\r\n")
                if args.expected_output else b"Hello ReEmotion!\r\n")
    client_path = args.client.resolve(strict=True)
    spec = importlib.util.spec_from_file_location("playdebug", client_path)
    client_module = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = client_module
    spec.loader.exec_module(client_module)
    binary = shutil.which(args.play)
    require(binary is not None, "Play! executable was not found")
    binary = str(Path(binary).resolve())

    output = args.output_dir.resolve()
    output.mkdir(parents=True, exist_ok=True)
    (output / "report.json").unlink(missing_ok=True)
    with socket.socket() as probe:
        probe.bind(("127.0.0.1", args.port))
    # Play!'s portable mode isolates its settings, saves, and memory cards.
    (output / "portable.txt").touch()
    config = output / "Play Data Files"
    config.mkdir(exist_ok=True)
    (config / "config.xml").write_text(
        '<Config><Preference Name="video.gshandler" Type="integer" Value="0"/>'
        '<Preference Name="ui.showexitconfirmation" Type="boolean" Value="false"/>'
        + ('<Preference Name="ps2.host.directory.v2" Type="path" Value=' +
           quoteattr(str(elf.parent)) + '/>' if args.pss else '') +
        '</Config>\n', encoding="utf-8")
    # Play! appends stdout to disk even across process restarts.
    stdout_file = config / "ps2_stdout.txt"
    stdout_offset = stdout_file.stat().st_size if stdout_file.exists() else 0
    env = dict(os.environ, QT_QPA_PLATFORM="offscreen" if args.headless else "xcb", XDG_CONFIG_HOME=str(output))
    version = subprocess.check_output([binary, "--version"], env=env,
                                     text=True, timeout=10).strip()
    (output / "disassembly.txt").write_text(assembly, encoding="utf-8")
    command = [binary, "--remote-debug", f"127.0.0.1:{args.port}", "--elf", str(elf)]
    if args.headless: command.insert(1,"--headless")
    if args.pss and args.headless: command[1:1] = ['--audio-wav', str(output / 'audio.wav')]
    with (output / "runtime.log").open("wb") as log:
        process = subprocess.Popen(command, cwd=output, env=env,
                                   stdout=log, stderr=subprocess.STDOUT)
        try:
            deadline = time.monotonic() + args.timeout
            while True:
                require(process.poll() is None, "Play! exited; inspect runtime.log")
                try:
                    client = client_module.Client(port=args.port, timeout=5)
                    break
                except ConnectionRefusedError:
                    require(time.monotonic() < deadline,
                            "Debugger did not start; inspect runtime.log")
                    time.sleep(0.1)
            # Connecting pauses the whole reference VM. Keep one session.
            with client:
                before = client.status()
                require(before["program"] == elf.name, "Wrong guest program loaded")
                require(int(client.elf_header()["entry"], 16) == entry,
                        "Wrong ELF entry loaded")
                for address, payload in segments:
                    for offset in range(0, len(payload), 65536):
                        expected_chunk = payload[offset:offset + 65536]
                        loaded = client.memory_read(address=address + offset, size=len(expected_chunk), cpu="ee")
                        require(loaded == expected_chunk, "Loaded guest bytes differ from the ELF")
                done = symbols["pss_complete"] if args.pss else symbols["serial_done"]
                client.breakpoints_add(cpu="ee", address=hex(done))
                client.resume()
                # Mutations are issued once; a timed-out continue is not retried.
                try:
                    stopped = client.wait_event(
                        "stopped", timeout=args.timeout,
                        predicate=lambda event: event["data"].get("reason") == "breakpoint"
                        and int(event["data"]["stopped_pc"], 16) == done)
                except client_module.DebugError:
                    if args.pss:
                        client.pause()
                        diagnostic = dict(status=client.status(), ee=client.registers('ee'),
                                          iop=client.registers('iop'),
                                          modules=client.call('modules', cpu='iop'),
                                          threads=client.call('kernel.objects', cpu='iop', type=1))
                        (output / 'incomplete.json').write_text(json.dumps(diagnostic, indent=2) + '\n')
                        (output / 'pss_stats.bin').write_bytes(client.memory_read(
                            address=symbols['pss_stats'], size=108, cpu='ee'))
                    raise
                registers = client.registers("ee")
                stdout = base64.b64decode(client.logs_read(
                    channel="stdout", offset=stdout_offset, size=65536)["data"], validate=True)
                failures = []
                if not args.ipu and not args.pss and stdout != expected:
                    failures.append("Serial output differs from the expected output")
                if int(registers["pc"], 16) != done:
                    failures.append("Wrong completion PC")
                if not args.ipu and not args.pss and int(registers["gpr.V0"], 16) != 0:
                    failures.append("Guest returned failure")
                if not args.pss and int(registers["gpr.SP"], 16) & 0xffffffff != symbols["serial_stack_end"]:
                    failures.append("Guest stack was not restored")
                report = {
                    "result": "fail" if failures else "pass", "failures": failures,
                    "reference": version,
                    "binary_sha256": hashlib.sha256(Path(binary).read_bytes()).hexdigest(),
                    "tool_sha256": hashlib.sha256(Path(__file__).read_bytes()).hexdigest(),
                    "elf": str(elf), "elf_sha256": hashlib.sha256(data).hexdigest(),
                    "entry": hex(entry), "done": hex(done),
                    "before": before, "stopped": stopped, "after": client.status(),
                    "stdout_offset": stdout_offset,
                    "stdout": stdout.decode("ascii"), "registers": registers,
                }
                if args.ipu:
                    report["ipu"] = inspect_ipu_output(stdout, output)
                    require(len(report["ipu"]["cases"]) == 7,"Incomplete IPU reference output")
                    report["result"] = "pass" if report["ipu"]["literal_pass"] and not failures else "differences"
                if args.pss:
                    from pss_fixture import inspect_output
                    report['pss'] = inspect_output(stdout)
                    report['result'] = 'pass' if report['pss']['passed'] and not failures else 'fail'
                    count = struct.unpack('<I', client.memory_read(address=symbols['pss_point_count'], size=4, cpu='ee'))[0]
                    require(count <= 4096, 'Invalid PSS trace count')
                    for name, size in (('pss_stats', 108), ('pss_points', count * 20)):
                        raw = b''.join(client.memory_read(address=symbols[name] + at,
                            size=min(65536, size-at), cpu='ee') for at in range(0, size, 65536))
                        (output / (name + '.bin')).write_bytes(raw)
                    if 'dma_sources' in symbols:
                        n = struct.unpack_from('<I', (output / 'pss_stats.bin').read_bytes(), 14*4)[0]
                        require(n <= 16*1024*1024, 'Invalid diagnostic DMA source size')
                        raw = b''.join(client.memory_read(address=symbols['dma_sources'] + at,
                            size=min(65536,n-at), cpu='ee') for at in range(0,n,65536))
                        (output / 'video-input.bin').write_bytes(raw)
                    if report['pss']['checks']:
                        client.screenshot(str(output / 'last-frame.png'))
                (output / "report.json").write_text(
                    json.dumps(report, indent=2) + "\n", encoding="utf-8")
                (output / "serial.txt").write_bytes(stdout)
                print(stdout.decode("ascii"), end="")
                print(f"Report: {output / 'report.json'}")
                require(not failures, "; ".join(failures))
                if args.pss:
                    require(report['pss']['passed'], 'Controlled PSS guest reported failure')
                    print(f'PASS: pss_complete={done:#010x}; literal content checks passed')
                else:
                    print(f"Captured: serial_done={done:#010x}; v0={registers['gpr.V0']}; SP restored" if args.ipu else f"PASS: serial_done={done:#010x}; v0=0; SP restored")
        finally:
            process.terminate()
            try:
                process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait(timeout=5)
    if args.pss and args.headless:
        from pss_fixture import inspect_audio
        report['audio'] = inspect_audio(output / 'audio.wav')
        if not report['audio']['passed']: report['result'] = 'fail'
        (output / 'report.json').write_text(json.dumps(report, indent=2) + '\n')
        require(report['audio']['passed'], 'PSS captured tones/channels differ; inspect the unmodified WAV')


def inspect_ipu_output(data, output):
    rows = re.findall(rb'IPU case=([0-9a-f]{8}) actual=([0-9a-f]{8}) expected=([0-9a-f]{8})',data)
    payloads = re.findall(rb'IPU bytes=([0-9a-f]{8}) data=([0-9a-f]*)',data)
    cases=[]
    for (index, actual, expected),(size, payload) in zip(rows,payloads):
        raw=bytes.fromhex(payload.decode()); require(len(raw)==int(size,16),'Truncated IPU output')
        n=int(index,16);(output/f'case-{n}.bin').write_bytes(raw)
        cases.append({'case':n,'actual':actual.decode(),'expected':expected.decode(),
                      'literal_match':actual==expected,'bytes':len(raw),'sha256':hashlib.sha256(raw).hexdigest()})
    async_rows = re.findall(rb'IPU async=([0-9a-f]{8}) actual=([0-9a-f]{8}) expected=([0-9a-f]{8})', data)
    asynchronous = [{'case':int(i,16),'actual':a.decode(),'expected':e.decode(),
                     'literal_match':a==e} for i,a,e in async_rows]
    return {'cases':cases,'async_cases':asynchronous,
            'async_literal_pass':sorted(c['case'] for c in asynchronous)==list(range(13)) and all(c['literal_match'] for c in asynchronous),
            'literal_pass':sorted(c['case'] for c in cases)==list(range(7)) and
                sorted(c['case'] for c in asynchronous)==list(range(13)) and
                all(c['literal_match'] for c in cases+asynchronous) and b'IPU suite PASS' in data,
            'note':'Reference conversion/IDCT differences are retained; expected literals are unchanged.'}

def validate_ipu_pcsx2(args):
    root=args.output_dir.resolve();root.mkdir(parents=True,exist_ok=True)
    state=root/'state';settings=state/'PCSX2'/'inis';settings.mkdir(parents=True,exist_ok=True)
    require(args.bios and args.bios.is_file(),'IPU PCSX2 reference requires an existing BIOS file')
    (settings/'PCSX2.ini').write_text(
        '[UI]\nSettingsVersion = 1\nSetupWizardIncomplete = false\nConfirmShutdown = false\n'
        'PauseOnFocusLoss = false\n[Folders]\nBios = '+str(args.bios.resolve().parent)+'\n'
        '[Filenames]\nBIOS = '+args.bios.name+'\n[MemoryCards]\nSlot1_Enable = false\nSlot2_Enable = false\n'
        '[EmuCore/GS]\nRenderer = 14\n[SPU2/Output]\nBackend = Null\n'
        + ('[EmuCore]\nHostFs = true\n' if args.pss else '') +
        '[Logging]\nEnableFileLogging = true\nEnableSystemConsole = true\nEnableEEConsole = true\n')
    log=root/'emulog.txt';log.unlink(missing_ok=True)
    command=[str(args.pcsx2.resolve()),'-batch','-nogui','-datapath',str(state),'-logfile',str(log),'-fastboot','-elf',str(args.elf.resolve())]
    env=dict(os.environ);env.setdefault('QT_QPA_PLATFORM','xcb');require(env.get('DISPLAY') or env.get('WAYLAND_DISPLAY'),'PCSX2 full-system capture needs an existing display session')
    with (root/'runtime.log').open('wb') as file:
        p=subprocess.Popen(command,env=env,stdout=file,stderr=subprocess.STDOUT)
        try:
            end=time.monotonic()+args.timeout
            while time.monotonic()<end:
                text=log.read_bytes() if log.exists() else b''
                if (b'PSS suite ' if args.pss else b'IPU suite ') in text:break
                require(p.poll() is None,'PCSX2 exited before completing IPU fixture');time.sleep(.1)
            if args.pss:
                from pss_fixture import inspect_output
                result = inspect_output(text)
            else:
                result=inspect_ipu_output(text,root)
            passed = result['passed'] if args.pss else result['literal_pass']
            report={'result':'pass' if passed else 'differences','command':command,'elf_sha256':hashlib.sha256(args.elf.read_bytes()).hexdigest(),
                    'renderer':'hardware Vulkan; full-system IPU execution',('pss' if args.pss else 'ipu'):result,
                    'binary_sha256':hashlib.sha256(args.pcsx2.read_bytes()).hexdigest(),
                    'tool_sha256':hashlib.sha256(Path(__file__).read_bytes()).hexdigest(),
                    'version':subprocess.run([str(args.pcsx2.resolve()),'-version'],env=dict(env,QT_QPA_PLATFORM='offscreen'),text=True,stdout=subprocess.PIPE,stderr=subprocess.STDOUT,timeout=10).stdout.strip()}
            (root/'report.json').write_text(json.dumps(report,indent=2)+'\n')
            require(result['passed'] if args.pss else len(result['cases']) == 7,
                    'PCSX2 media fixture incomplete or failed; inspect logs')
        finally:
            p.terminate()
            try:p.wait(timeout=10)
            except subprocess.TimeoutExpired:p.kill();p.wait()


def validate_audio_fixtures(args):
    """Replay bounded controlled traces through the original Play! SPU library."""
    from audio_spectrum import analyze
    source = args.play_source.resolve(strict=True)
    build = args.play_build.resolve(strict=True)
    revision = subprocess.check_output(['git', '-C', str(source), 'rev-parse', 'HEAD'], text=True).strip()
    pinned = '16e908706f5f172eb6deb936276fcb43b3d52e09'
    source_hashes = {}
    for name in ('Iop_SpuBase.cpp', 'Iop_SpuBase.h', 'Iop_Spu2.cpp', 'Iop_Spu2.h',
                 'Iop_Spu2_Core.cpp', 'Iop_Spu2_Core.h'):
        relative = 'Source/iop/' + name
        original = subprocess.check_output(['git', '-C', str(source), 'show', pinned + ':' + relative])
        current = (source / relative).read_bytes()
        require(current == original, 'Reference SPU source differs from pinned revision: ' + relative)
        source_hashes[relative] = hashlib.sha256(current).hexdigest()
    output = args.output_dir.resolve()
    output.mkdir(parents=True, exist_ok=True)
    core = build / 'Source/ui_qt/Source'
    libraries = [core / 'libPlayCore.a', core / 'Framework/libFramework.a',
                 core / 'Framework/zstd_zlibwrapper/liblibzstd_zlibwrapper_static.a',
                 core / 'Framework/zstd_zlibwrapper/zstd/lib/libzstd.a']
    require(all(path.is_file() for path in libraries), 'Build the pinned Play! reference first')
    adapter = Path(__file__).with_name('spu_audio_reference.cpp')
    command = [shutil.which('c++') or 'c++', '-std=c++20', '-O2', '-DNDEBUG',
               '-I', str(source / 'Source'), '-I', str(source / 'deps/Framework/include'),
               '-I', str(source / 'deps/CodeGen/include'), str(adapter),
               '-Wl,--start-group', *map(str, libraries), '-Wl,--end-group',
               '-lz', '-lbz2', '-lpthread', '-o', str(output / 'play-spu-reference')]
    with (output / 'reference-build.log').open('w') as log:
        subprocess.run(command, stdout=log, stderr=subprocess.STDOUT, check=True, timeout=120)
    report = {'play_revision': revision, 'spu_source_revision': pinned, 'spu_source_sha256': source_hashes,
              'reference_kind': 'original Play! SPU library, not full-system or hardware',
              'algorithm_provenance': 'shared BSD algorithm ancestry; not an independent arithmetic oracle',
              'build_command': command,
              'library_sha256': {str(path): hashlib.sha256(path.read_bytes()).hexdigest() for path in libraries},
              'tool_sha256': {path.name: hashlib.sha256(path.read_bytes()).hexdigest() for path in
                             (Path(__file__), adapter, Path(__file__).with_name('audio_spectrum.py'))},
              'cases': []}
    traces = sorted(args.audio_fixtures.resolve(strict=True).glob('*.spu'))
    require(traces, 'No controlled .spu traces found; export with REEMOTION_TEST_AUDIO_EXPORT')
    for trace in traces:
        actual = trace.with_suffix('.reemotion.wav')
        actual_status = trace.with_suffix('.reemotion.txt')
        require(actual.is_file() and actual_status.is_file(), 'Missing ReEmotion recording or status: ' + str(trace))
        directory = output / trace.stem
        directory.mkdir(exist_ok=True)
        for path in (trace, actual, actual_status):
            destination = directory / path.name
            if path.resolve() != destination.resolve():
                shutil.copyfile(path, destination)
        reference = directory / 'play.wav'
        status = directory / 'play.txt'
        with (directory / 'reference.log').open('w') as log:
            subprocess.run([str(output / 'play-spu-reference'), str(trace), str(reference), str(status)],
                           stdout=log, stderr=subprocess.STDOUT, check=True, timeout=30)
        analysis = analyze(actual, reference, directory)
        case = {'name': trace.stem, 'input_sha256': hashlib.sha256(trace.read_bytes()).hexdigest(),
                'status_identical': actual_status.read_bytes() == status.read_bytes(),
                'comparison': analysis['comparison']}
        report['cases'].append(case)
        print(trace.stem, 'PCM identical:', case['comparison']['identical'], 'status identical:', case['status_identical'])
    report['pass'] = all(row['comparison']['identical'] and row['status_identical'] for row in report['cases'])
    (output / 'reference-report.json').write_text(json.dumps(report, indent=2) + '\n')
    require(report['pass'], 'Audio reference differences; inspect per-case reports and recordings')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--elf", type=Path)
    parser.add_argument("--client", type=Path,
                        help="Path to Play!'s external playdebug.py")
    parser.add_argument("--play", default="Play")
    parser.add_argument("--output-dir", type=Path, required=True,
                        help="Dedicated validation directory; settings are written here")
    parser.add_argument("--port", type=int, default=28021,
                        help="Unused loopback debugger port")
    parser.add_argument("--timeout", type=float, default=20)
    parser.add_argument("--expected-output", type=Path,
                        help="Expected serial text file (LF or CRLF); defaults to Hello ReEmotion")
    parser.add_argument("--audio-actual", type=Path,
                        help="Analyze a recorded stereo S16 WAV instead of running serial homebrew")
    parser.add_argument("--audio-reference", type=Path,
                        help="Compare unadjusted samples and per-channel Welch spectra with this WAV")
    parser.add_argument("--audio-require-identical", action="store_true",
                        help="Fail unless both WAVs have identical lengths and PCM samples")
    parser.add_argument("--audio-fixtures", type=Path,
                        help="Replay exported .spu inputs through the original pinned Play! SPU library")
    parser.add_argument("--play-source", type=Path)
    parser.add_argument("--play-build", type=Path)
    parser.add_argument("--headless", action="store_true", help="Use Play! hardware Vulkan without a window")
    parser.add_argument("--ipu", action="store_true", help="Capture the controlled IPU group including known reference differences")
    parser.add_argument("--pss-generate", action="store_true", help="Generate synthetic MPEG2/PSS and stereo PCM for homebrew-pss")
    parser.add_argument("--pss", action="store_true", help="Run the controlled SDK PSS/IPU/IOP/SPU2 homebrew")
    parser.add_argument("--kernel-cycles", action="store_true", help="Measure original EE/IOP BIOS service windows using the cycle-mode homebrew-iop ELF")
    parser.add_argument("--runtime", type=Path, help="Existing reemotion_gs_tests executable for controlled PSS capture")
    parser.add_argument("--package", type=Path, help="Precompiled PSS host ELF for --runtime")
    parser.add_argument("--pss-seconds", type=int, default=6)
    parser.add_argument("--pss-width", type=int, default=640)
    parser.add_argument("--pss-height", type=int, default=480)
    parser.add_argument("--pss-sdk", type=Path, help="Copy the installed freesd module unchanged and record its provenance")
    parser.add_argument("--pss-intra", action="store_true", help="Generate an I-only control alongside the ordinary I/P/B diagnostic")
    parser.add_argument("--pcsx2", type=Path, help="Full-system PCSX2 reference executable")
    parser.add_argument("--bios", type=Path, help="Existing BIOS file for the full-system reference")
    args = parser.parse_args()
    require(1 <= args.port <= 65535 and args.timeout > 0, "Invalid port or timeout")
    if args.kernel_cycles:
        require(args.elf and args.pcsx2 and args.bios, '--kernel-cycles requires --elf, --pcsx2 and --bios')
        from kernel_cycle_fixture import validate
        report = validate(args)
        print(json.dumps({'result':report['result'],'EE_cases':len(report['EE']['rows']),
                          'IOP_cases':len(report['IOP']['rows']),'report':str(args.output_dir/'report.json')},indent=2))
    elif args.pss_generate:
        from pss_fixture import generate
        report = generate(args.output_dir, args.pss_seconds, args.pss_width, args.pss_height, args.pss_sdk, args.pss_intra)
        print(json.dumps(report, indent=2))
    elif args.pss and args.runtime:
        require(args.elf and args.package, '--pss --runtime requires guest --elf and host --package')
        from pss_fixture import validate_runtime
        validate_runtime(args)
    elif (args.ipu or args.pss) and args.pcsx2:
        require(args.elf, "--elf is required")
        validate_ipu_pcsx2(args)
    elif args.audio_fixtures:
        require(args.play_source and args.play_build, '--audio-fixtures requires --play-source and --play-build')
        require(not args.audio_actual and not args.audio_reference, 'Choose fixture replay or WAV analysis')
        validate_audio_fixtures(args)
    elif args.audio_actual:
        from audio_spectrum import analyze
        require(not args.audio_require_identical or args.audio_reference,
                '--audio-require-identical requires --audio-reference')
        report = analyze(args.audio_actual, args.audio_reference, args.output_dir)
        print(json.dumps(report, indent=2))
        require(not args.audio_require_identical or report['comparison']['identical'],
                'Recorded PCM differs; inspect report.json and spectrum.png')
    else:
        require(args.elf and args.client, '--elf and --client are required')
        require(not args.audio_reference and not args.audio_require_identical,
                'Audio comparison options require --audio-actual')
        validate(args)


if __name__ == "__main__":
    main()

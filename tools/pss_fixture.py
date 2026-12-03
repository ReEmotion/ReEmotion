"""Controlled, redistributable MPEG/PSS input for the guest media diagnostic.

Imported by validate_serial_homebrew.py; deliberately not another CLI entry.
Only the small generated MPEG-2/PES subset is supported by the guest fixture.
"""

import hashlib
import json
from pathlib import Path
import struct
import subprocess
import wave
import re
import os
import shutil
import time
import math
import array
import sys


def inspect_audio(path):
    """Check the generated channel tones without resampling/gain adjustment.

    This proves signal/channel presence, not complete SPU2 sample accuracy.
    The original WAV is retained; the analyzed steady window is explicit.
    """
    with wave.open(str(path), 'rb') as wav:
        rate, frames = wav.getframerate(), wav.getnframes()
        if wav.getnchannels() != 2 or wav.getsampwidth() != 2:
            raise ValueError('Expected captured stereo S16 PCM')
        samples = array.array('h', wav.readframes(frames))
    if sys.byteorder != 'little': samples.byteswap()
    first = next((i for i in range(frames) if max(abs(samples[2*i]), abs(samples[2*i+1])) >= 32), None)
    if first is None:
        return dict(passed=False, rate=rate, frames=frames, reason='silent capture')
    start = first + rate // 4
    count = min(16384, frames - start)
    if count < 2048:
        return dict(passed=False, rate=rate, frames=frames, reason='insufficient signal window')
    channels = []
    for channel, expected, other in ((0, 440, 880), (1, 880, 440)):
        data = samples[2*start+channel:2*(start+count):2]
        def amplitude(frequency):
            z = sum(value * (0.5 - 0.5*math.cos(2*math.pi*i/(count-1))) *
                    complex(math.cos(2*math.pi*frequency*i/rate),
                            -math.sin(2*math.pi*frequency*i/rate))
                    for i, value in enumerate(data))
            return abs(z) / count
        wanted, wrong = amplitude(expected), amplitude(other)
        channels.append(dict(expected_hz=expected, expected_amplitude=wanted,
                             other_hz=other, other_amplitude=wrong,
                             passed=wanted > 16 and wanted > wrong*10))
    return dict(passed=all(c['passed'] for c in channels), rate=rate, frames=frames,
                first_signal_frame=first, window_start_frame=start, window_frames=count,
                channels=channels, sha256=hashlib.sha256(Path(path).read_bytes()).hexdigest(),
                scope='Tone and channel presence only; unmodified raw capture, not exact SPU2 arithmetic acceptance.')


def validate_runtime(args):
    """Use the existing GS bounded diagnostic; its doctest alone is no oracle."""
    out = args.output_dir.resolve()
    out.mkdir(parents=True, exist_ok=True)
    package = out / 'homebrew-pss.host.elf'
    if args.package.resolve() != package:
        shutil.copyfile(args.package, package)
    (out / 'data').mkdir(exist_ok=True)
    for name in ('pss-libsd.irx', 'pss-pcm.irx'):
        shutil.copyfile(args.elf.resolve().parent / name, out / 'data' / name)
    env = dict(os.environ, SDL_VIDEODRIVER='dummy',
               REEMOTION_TEST_GAME_PACKAGE=str(package),
               REEMOTION_TEST_GAME_SECONDS=str(int(args.timeout)),
               REEMOTION_TEST_GAME_ENGINE='auto',
               REEMOTION_TEST_GAME_PROFILE_ENABLED='0',
               REEMOTION_TEST_GAME_AUDIO=str(out / 'audio.wav'))
    # This embedded fixture intentionally has no optical device dependency.
    for name in ('REEMOTION_TEST_GAME_ISO', 'REEMOTION_TEST_GAME_KEYS',
                 'REEMOTION_TEST_GAME_FRAMES', 'REEMOTION_TEST_GAME_FIRST_IMAGE',
                 'REEMOTION_TEST_GAME_PROFILE_TRACE'):
        env.pop(name, None)
    command = [str(args.runtime.resolve()), '--no-colors', '--test-case=GS bounded game startup']
    start = time.monotonic()
    completed = subprocess.run(command, env=env, stdout=subprocess.PIPE,
                               stderr=subprocess.STDOUT, timeout=args.timeout + 20)
    (out / 'runtime.log').write_bytes(completed.stdout)
    result = inspect_output(completed.stdout)
    result['passed'] &= completed.returncode == 0 and b'GAME exit=0 ' in completed.stdout
    audio = inspect_audio(out / 'audio.wav')
    result['passed'] &= audio['passed']
    report = dict(result='pass' if result['passed'] else 'fail', pss=result,
                  audio=audio,
                  command=command, wall_seconds=time.monotonic()-start,
                  package_sha256=hashlib.sha256(package.read_bytes()).hexdigest(),
                  runtime_sha256=hashlib.sha256(args.runtime.read_bytes()).hexdigest(),
                  note='Functional diagnostic with profiling capture disabled; not a game/PCSX2 performance comparison.')
    (out / 'report.json').write_text(json.dumps(report, indent=2) + '\n')
    print(completed.stdout.decode(errors='replace'), end='')
    if not result['passed']:
        raise RuntimeError('PSS Runtime content/exit validation failed; doctest status alone is insufficient')
    return report


def inspect_output(data):
    rows = re.findall(rb'PSS (.*?) actual=([0-9a-f]{8}) expected=([0-9a-f]{8}) (PASS|FAIL)', data)
    expected = {'pictures', 'audio accepted', 'audio sent', 'audio checksum',
                'source consumed', 'video starvation', 'trace drops', 'IOP consumed', 'IOP checksum'}
    checks = [dict(name=n.decode(), actual=int(a, 16), expected=int(e, 16),
                   passed=a == e and status == b'PASS') for n, a, e, status in rows]
    metrics = {n.decode(): int(v, 16) for n, v in
               re.findall(rb'PSS metric ([^=\r\n]+)=([0-9a-f]{8})', data)}
    return dict(checks=checks, metrics=metrics,
                passed=len(checks) == len(expected) and {r['name'] for r in checks} == expected
                and all(r['passed'] for r in checks) and b'PSS suite PASS' in data)


def prepare_sdk(output, sdk):
    """Copy the installed AFL2 freesd module without changing its bytes."""
    sdk = Path(sdk).resolve(strict=True)
    library = (sdk / 'iop/irx/libsd.irx').read_bytes()
    (output / 'pss-libsd.irx').write_bytes(library)
    (output / 'sdk-modules.json').write_text(json.dumps(dict(
        sdk=str(sdk), libsd_sha256=hashlib.sha256(library).hexdigest(),
        changed_bytes=[], note='Unmodified installed freesd AFL2; diagnostic PCM server uses its stable1.4 imports.'
    ), indent=2) + '\n')


def generate(output, seconds=6, width=640, height=480, sdk=None, intra=False):
    output = Path(output).resolve()
    output.mkdir(parents=True, exist_ok=True)
    if sdk is not None:
        prepare_sdk(output, sdk)
    if not (1 <= seconds <= 10 and width % 64 == 0 and height % 16 == 0
            and 64 <= width <= 640 and 32 <= height <= 480):
        raise ValueError('Expected 1..10 seconds and aligned dimensions <=640x480')
    video = output / 'video.m2v'
    pcm = output / 'audio.pcm'
    commands = [
        ['ffmpeg', '-hide_banner', '-loglevel', 'error', '-y', '-f', 'lavfi',
         '-i', f'testsrc2=size={width}x{height}:rate=30:duration={seconds}',
         '-vf', 'tpad=stop_mode=clone:stop=1', '-frames:v', str(seconds*30+1),
         '-an', '-c:v', 'mpeg2video', '-pix_fmt', 'yuv420p', '-g', '1' if intra else '15',
         '-bf', '0' if intra else '2', '-q:v', '5', '-threads', '1', '-flags', '+bitexact',
         '-f', 'mpeg2video', str(video)],
        ['ffmpeg', '-hide_banner', '-loglevel', 'error', '-y', '-f', 'lavfi',
         '-i', 'aevalsrc=0.2*sin(2*PI*440*t)|0.2*sin(2*PI*880*t):s=48000',
         '-t', str(seconds), '-c:a', 'pcm_s16le', '-f', 's16le', str(pcm)],
    ]
    for command in commands:
        subprocess.run(command, check=True, timeout=120)
    es = video.read_bytes()
    # The elementary encoder need not append sequence_end_code. Supplying it
    # makes EOF explicit to the real SDK decoder, without inventing a picture.
    if not es.endswith(b'\x00\x00\x01\xb7'):
        es += b'\x00\x00\x01\xb7'
        video.write_bytes(es)
    audio = pcm.read_bytes()
    assert len(audio) == seconds * 48000 * 4
    padding = (-len(audio)) % 1024
    audio += bytes(padding)
    pcm.write_bytes(audio)
    with wave.open(str(output / 'source.wav'), 'wb') as wav:
        wav.setparams((2, 2, 48000, 0, 'NONE', 'not compressed'))
        wav.writeframes(audio)
    # Sony-style PCM channel blocks: 256 left S16 samples then256 right.
    planar = bytearray()
    for start in range(0, len(audio), 1024):
        block = audio[start:start + 1024]
        planar += b''.join(block[i:i + 2] for i in range(0, 1024, 4))
        planar += b''.join(block[i:i + 2] for i in range(2, 1024, 4))

    def pts(value):
        return bytes((0x21 | ((value >> 29) & 14), (value >> 22) & 255,
                      1 | ((value >> 14) & 254), (value >> 7) & 255,
                      1 | ((value << 1) & 254)))

    def pes(stream, payload, timestamp):
        body = b'\x80\x80\x05' + pts(timestamp) + payload
        assert len(body) <= 65535
        return b'\x00\x00\x01' + bytes((stream,)) + struct.pack('>H', len(body)) + body

    # Fixed MPEG2 pack header, SCR0; timestamps live on PES records. This is a
    # controlled source, not a general-purpose PSS muxer or disc authoring tool.
    pack = bytes.fromhex('000001ba440004000401000003f8')
    mux = bytearray(pack)
    chunks = (len(planar) + 2047) // 2048
    cursor = 0
    for i in range(chunks):
        timestamp = i * 512 * 90000 // 48000
        mux += pes(0xbd, b'\xff\xa0\x00\x00' + planar[i * 2048:(i + 1) * 2048], timestamp)
        end = len(es) * (i + 1) // chunks
        while cursor < end:
            stop = min(end, cursor + 4096)
            mux += pes(0xe0, es[cursor:stop], timestamp)
            cursor = stop
    assert cursor == len(es)
    mux += b'\x00\x00\x01\xb9'
    (output / 'movie.pss').write_bytes(mux)
    planar_checksum = 2166136261
    for byte in planar:
        planar_checksum = ((planar_checksum ^ byte) * 16777619) & 0xffffffff
    # FNV1a is only a diagnostic content checksum, not an identity algorithm.
    checksum = 2166136261
    for byte in audio:
        checksum = ((checksum ^ byte) * 16777619) & 0xffffffff
    (output / 'media_config.h').write_text(
        f'#define MEDIA_WIDTH {width}\n#define MEDIA_HEIGHT {height}\n'
        f'#define MEDIA_PICTURES {seconds * 30}\n#define MEDIA_AUDIO_BYTES {len(audio)}u\n'
        f'#define MEDIA_VIDEO_BYTES {len(es)}u\n'
        f'#define MEDIA_AUDIO_FNV 0x{checksum:08x}u\n#define MEDIA_PLANAR_FNV 0x{planar_checksum:08x}u\n')
    report = dict(seconds=seconds, width=width, height=height, pictures=seconds * 30,
                  picture_mode='I only control' if intra else 'I/P/B',
                  input_pictures=seconds*30+1,
                  terminal_picture='One real cloned guard picture releases the SDK reference-picture delay; not displayed/countable content.',
                  sample_rate=48000, channels=2, audio_bytes=len(audio),
                  audio_padding_frames=padding // 4,
                  left_hz=440, right_hz=880, pcm_fnv1a=f'{checksum:08x}',
                  source='FFmpeg testsrc2 and synthetic two-channel sine; no game bytes',
                  commands=commands,
                  ffmpeg=subprocess.check_output(['ffmpeg', '-version'], text=True).splitlines()[0],
                  sha256={p.name: hashlib.sha256(p.read_bytes()).hexdigest()
                          for p in (video, pcm, output / 'source.wav', output / 'movie.pss')})
    (output / 'fixture.json').write_text(json.dumps(report, indent=2) + '\n')
    return report

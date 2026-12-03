"""WAV analysis used by validate_serial_homebrew; no separate entry point.

NumPy and matplotlib are optional manual-analysis dependencies. No alignment,
gain normalization, resampling, or emulator-specific acceptance threshold.
"""

import hashlib
import json
from pathlib import Path
import wave


def read_wave(path):
    import numpy as np
    path = Path(path).resolve(strict=True)
    with wave.open(str(path), 'rb') as stream:
        rate = stream.getframerate()
        if (stream.getnchannels(), stream.getsampwidth(), stream.getcomptype()) != (2, 2, 'NONE') or not 8000 <= rate <= 192000:
            raise RuntimeError('Expected uncompressed stereo S16 WAV at 8..192 kHz: ' + str(path))
        frames = stream.getnframes()
        if not 4096 <= frames <= rate * 120:
            raise RuntimeError('Capture must contain 4096 frames to 120 seconds')
        raw = stream.readframes(frames)
        if len(raw) != frames * 4:
            raise RuntimeError('Truncated WAV data: ' + str(path))
    return np.frombuffer(raw, dtype='<i2').reshape(-1, 2), {
        'file': str(path), 'sha256': hashlib.sha256(path.read_bytes()).hexdigest(),
        'frames': frames, 'seconds': frames / rate, 'sample_rate': rate,
        'channels': 2, 'format': 'S16LE',
    }


def spectrum(samples, rate=48000):
    import numpy as np
    # Welch: fixed4096 sample periodic Hann, half overlap; no segment padding.
    length = 4096
    window = np.hanning(length + 1)[:-1]
    density = np.zeros((length // 2 + 1, 2), dtype=np.float64)
    count = 0
    for at in range(0, len(samples) - length + 1, length // 2):
        segment = samples[at:at + length].astype(np.float64) / 32768
        transformed = np.fft.rfft(segment * window[:, None], axis=0)
        density += transformed.real ** 2 + transformed.imag ** 2
        count += 1
    density /= count * rate * np.sum(window ** 2)
    density[1:-1] *= 2
    return np.fft.rfftfreq(length, 1 / rate), density


def describe(samples, frequencies, density):
    import numpy as np
    values = samples.astype(np.float64) / 32768
    result = []
    for channel in range(2):
        data = values[:, channel]
        rms = float(np.sqrt(np.mean(data ** 2)))
        non_dc = density[1:, channel]
        peak_bin = int(np.argmax(non_dc)) + 1
        bands = {}
        edges = [0, 80, 250, 1000, 4000, 8000, 16000, 24001]
        for low, high in zip(edges, edges[1:]):
            selected = (frequencies >= low) & (frequencies < high)
            power = float(np.sum(density[selected, channel]) * (frequencies[1] - frequencies[0]))
            bands[f'{low}-{min(high, 24000)}Hz'] = power
        result.append({
            'channel': 'left' if channel == 0 else 'right',
            'rms': rms, 'rms_dbfs': 20 * float(np.log10(rms)) if rms else None,
            'peak': float(np.max(np.abs(data))), 'dc': float(np.mean(data)),
            'nonzero_samples': int(np.count_nonzero(samples[:, channel])),
            'clipped_samples': int(np.count_nonzero(
                (samples[:, channel] == -32768) | (samples[:, channel] == 32767))),
            'dominant_non_dc_hz': float(frequencies[peak_bin])
                if float(np.max(non_dc)) else None,
            'band_power': bands,
        })
    return result


def analyze(actual_path, reference_path, output):
    import numpy as np
    import matplotlib
    matplotlib.use('Agg')
    import matplotlib.pyplot as plt

    output = Path(output).resolve()
    output.mkdir(parents=True, exist_ok=True)
    actual, actual_info = read_wave(actual_path)
    frequencies, actual_density = spectrum(actual, actual_info['sample_rate'])
    actual_info['measurements'] = describe(actual, frequencies, actual_density)
    report = {
        'method': {'window': 'periodic Hann', 'samples': 4096, 'overlap': 2048,
                   'actual_frequency_resolution_hz': actual_info['sample_rate'] / 4096, 'gain_adjustment': False,
                   'time_alignment': False, 'resampling': False,
                   'threshold': 'none; spectrum similarity alone is not SPU2 acceptance'},
        'actual': actual_info,
    }
    reference_density = None
    if reference_path:
        reference, reference_info = read_wave(reference_path)
        reference_frequencies, reference_density = spectrum(reference, reference_info['sample_rate'])
        reference_info['measurements'] = describe(reference, reference_frequencies, reference_density)
        count = min(len(actual), len(reference))
        delta = actual[:count].astype(np.int32) - reference[:count].astype(np.int32)
        positions = np.argwhere(delta != 0)
        report['reference'] = reference_info
        same_rate = actual_info['sample_rate'] == reference_info['sample_rate']
        reference_common = np.stack([np.interp(frequencies, reference_frequencies, reference_density[:, c], right=0) for c in range(2)], axis=1)
        report['method']['reference_frequency_resolution_hz'] = reference_info['sample_rate'] / 4096
        report['method']['spectral_grid_interpolation'] = not same_rate
        report['comparison'] = {
            'identical': same_rate and actual.shape == reference.shape and not len(positions),
            'sample_rates_equal': same_rate,
            'duration_difference_seconds': actual_info['seconds'] - reference_info['seconds'],
            'length_difference_frames': len(actual) - len(reference),
            'compared_prefix_frames': count if same_rate else None,
            'different_samples': len(positions) if same_rate else None,
            'first_difference_frame_channel': positions[0].tolist() if same_rate and len(positions) else None,
            'max_absolute_sample_difference': int(np.max(np.abs(delta))) if same_rate else None,
            'sample_rmse': np.sqrt(np.mean(delta.astype(np.float64) ** 2, axis=0)).tolist() if same_rate else None,
            'spectral_cosine': [float(np.clip(np.dot(actual_density[:, c], reference_common[:, c]) /
                (np.linalg.norm(actual_density[:, c]) * np.linalg.norm(reference_common[:, c])), -1, 1))
                if np.any(actual_density[:, c]) and np.any(reference_common[:, c]) else None
                for c in range(2)],
        }

    fig, axes = plt.subplots(2, 1, figsize=(11, 7), sharex=True, layout='constrained')
    columns = [frequencies, *actual_density.T]
    for channel, axis in enumerate(axes):
        axis.plot(frequencies, 10 * np.log10(np.maximum(actual_density[:, channel], 1e-18)),
                  label='Actual', linewidth=1)
        if reference_density is not None:
            axis.plot(reference_frequencies, 10 * np.log10(np.maximum(reference_density[:, channel], 1e-18)),
                      label='Reference', linewidth=0.9, linestyle='--')
        axis.set_title('Left' if channel == 0 else 'Right')
        axis.set_ylabel('PSD (dBFS/Hz)')
        axis.set_ylim(-160, 0)
        axis.set_xlim(0, actual_info['sample_rate'] / 2)
        axis.grid(True, alpha=0.3)
        axis.legend()
    axes[-1].set_xlabel('Frequency (Hz)')
    fig.suptitle('Stereo PCM — unadjusted Welch spectra')
    fig.savefig(output / 'spectrum.png', dpi=150)
    plt.close(fig)
    if reference_density is not None:
        columns.extend(reference_common.T)
    np.savetxt(output / 'spectrum.csv', np.stack(columns, axis=1), delimiter=',',
               header='hz,actual_left_psd,actual_right_psd' +
               (',reference_left_psd,reference_right_psd' if reference_density is not None else ''))
    (output / 'report.json').write_text(json.dumps(report, indent=2, allow_nan=False) + '\n')
    # Keep time information: a full-file average can hide missing notes/taps.
    fig, axes = plt.subplots(2, 1, figsize=(11, 6), sharex=True, layout='constrained')
    for channel, axis in enumerate(axes):
        # Truly silent windows have -inf dB; the plot floor handles them.
        with np.errstate(divide='ignore'):
            axis.specgram(actual[:, channel].astype(np.float64) / 32768, NFFT=1024,
                          Fs=actual_info['sample_rate'], noverlap=512,
                          vmin=-140, vmax=-20, cmap='magma')
        axis.set_ylabel(('Left' if channel == 0 else 'Right') + ' (Hz)')
    axes[-1].set_xlabel('Capture time (seconds)')
    fig.suptitle('Actual PCM spectrogram — original time and amplitude')
    fig.savefig(output / 'spectrogram.png', dpi=150)
    plt.close(fig)
    return report

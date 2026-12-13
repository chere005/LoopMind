"""Build the offline Concert Grand bank from the Salamander Grand Piano v3 FLACs.

Usage: python tools/piano/pack-grand.py path/to/SalamanderGrandPiano/Samples
Requires numpy and soundfile >= 0.13. See assets/piano/NOTICE.txt for source and licence.
"""
from concurrent.futures import ThreadPoolExecutor
from io import BytesIO
from pathlib import Path
import sys
from zipfile import ZipFile, ZipInfo

import numpy as np
import soundfile as sf


RATE = 48000
SOURCE = Path(sys.argv[1])
TARGET = Path(__file__).resolve().parents[2] / "assets/piano/ConcertGrand.zip"


def recordings():
    for key in range(21, 109, 3):
        name = ("C", "D#", "F#", "A")[key % 12 // 3] + str(key // 12 - 1)
        for velocity in range(1, 17):
            yield f"{name}v{velocity}", f"note-{key}-{velocity}", key
        if key < 89:
            for i, resonance in enumerate(("harmS", "harmL", "harmV3")):
                yield resonance + name, f"ring-{key}-{i}", 0
    for key in range(21, 109):
        yield f"rel{key - 20}", f"key-{key}", 0


def convert(entry):
    source, name, key = entry
    data, rate = sf.read(SOURCE / (source + ".flac"), dtype="float32")
    assert rate == RATE and data.shape[1] == 2
    if key:
        # Keep the hammer transient. Remove the variable lead-in of the recording
        # so quiet and loud strikes respond together, including in the bass.
        attack = np.abs(data[:RATE // 8]).max(axis=1)
        onset = np.argmax(attack > attack.max() * 0.028)
        start = max(0, onset - 72)
        seconds = np.interp(key, [21, 45, 60, 84, 108], [16, 13, 10, 5, 3])
        data = data[start:start + round(seconds * RATE)]
        data[:48] *= np.linspace(0, 1, 48)[:, None]
        # Let real decays run through. Fade to silence before the noise floor,
        # without looping any part of the recording.
        fade = min(len(data) // 4, RATE * 3)
        data[-fade:] *= (0.5 + 0.5 * np.cos(np.linspace(0, np.pi, fade)))[:, None]
    output = BytesIO()
    with sf.SoundFile(output, "w", rate, 2, format="OGG", subtype="VORBIS", compression_level=0.4) as stream:
        for i in range(0, len(data), 4096):
            stream.write(data[i:i + 4096])
    return name, output.getvalue()


if __name__ == "__main__":
    TARGET.parent.mkdir(exist_ok=True)
    with ThreadPoolExecutor(max_workers=6) as pool, ZipFile(TARGET.with_suffix(".tmp"), "w") as archive:
        for name, audio in pool.map(convert, recordings()):
            archive.writestr(ZipInfo(name + ".ogg"), audio)
    TARGET.with_suffix(".tmp").replace(TARGET)
    print(TARGET, TARGET.stat().st_size, "bytes")

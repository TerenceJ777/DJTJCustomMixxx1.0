#!/usr/bin/env python3
# [AI-generated begin] This file was written by an AI agent (Claude Code),
# based on the owner's STEM_Separator app (see AGENTS.md).
"""
Mixxx STEM Creator engine (DJTJ Custom Mixxx)
=============================================

Turns ONE song into ONE Native Instruments STEM file (``.stem.mp4``) that
Mixxx (and Traktor) load natively. This is the former standalone
``STEM_Separator`` app, merged into Mixxx: Mixxx runs this script in the
background when you press the STEM button / "Create STEM" menu entry.

What it does:
  1. Splits the song into drums / bass / melody / vocals with Demucs (AI).
  2. Encodes the full mix + the 4 stems to AAC.
  3. Muxes them into a single spec-compliant ``.stem.mp4`` with MP4Box:
       - track 1: full stereo mix (enabled, so normal players just play it)
       - tracks 2-5: the 4 stems (disabled)
       - a ``moov/udta/stem`` JSON box with stem names and colors

No separate per-stem audio files are kept. All intermediate audio lives in a
temporary folder that is deleted when the script finishes (or is cancelled).

Requirements
------------
  * Python >= 3.10 with ``demucs`` installed (use ``--setup`` to create a
    dedicated virtual environment automatically)
  * ffmpeg and MP4Box on PATH:  ``brew install ffmpeg gpac``

Usage
-----
  # One-time: create a virtual environment with Demucs in VENV_DIR
  python3 mixxx_stem_creator.py --setup VENV_DIR

  # Check that everything needed is installed
  python mixxx_stem_creator.py --check

  # Create a STEM file
  python mixxx_stem_creator.py "Song.mp3" -o "Song.stem.mp4"

Output protocol (stdout, one message per line, parsed by Mixxx)
---------------------------------------------------------------
  STATUS <text>      human readable status
  PROGRESS <float>   overall progress in percent (0-100)
  ERROR <text>       error description
  RESULT <path>      path of the finished .stem.mp4
Anything else (e.g. ffmpeg/pip output) is plain log text.

Exit codes: 0 ok, 1 failure, 2 Python packages missing,
            3 ffmpeg/MP4Box missing, 4 cancelled
"""

import argparse
import json
import os
import shutil
import signal
import subprocess
import sys
import tempfile
import venv
from pathlib import Path

EXIT_OK = 0
EXIT_FAILURE = 1
EXIT_MISSING_PYTHON_PACKAGES = 2
EXIT_MISSING_TOOLS = 3
EXIT_CANCELLED = 4

MIN_PYTHON = (3, 10)

# Models that produce exactly the 4 stems a STEM file needs.
SUPPORTED_MODELS = ("htdemucs", "htdemucs_ft")

# Stem order + labels/colors per the NI authoring guidelines
# (drums / bass / melody / vocals). "source" is the Demucs stem name.
STEM_SPEC = [
    {"source": "drums", "name": "Drums", "color": "#fd4a4a"},
    {"source": "bass", "name": "Bass", "color": "#ad65ff"},
    {"source": "other", "name": "Melody", "color": "#3ddc84"},
    {"source": "vocals", "name": "Vocals", "color": "#ffb454"},
]

AAC_BITRATE = "256k"  # per NI spec
SAMPLE_RATE = 44100

# GUI apps on macOS start with a minimal PATH, so make sure the usual
# Homebrew / MacPorts locations are searched for ffmpeg and MP4Box.
EXTRA_PATHS = ["/opt/homebrew/bin", "/usr/local/bin", "/opt/local/bin"]


class Cancelled(Exception):
    pass


# ---------------------------------------------------------------------------
# Output protocol helpers
# ---------------------------------------------------------------------------

def emit(kind: str, text) -> None:
    # Keep every message on a single line so Mixxx can parse it.
    line = str(text).replace("\r", " ").replace("\n", " ")
    print(f"{kind} {line}", flush=True)


def status(text: str) -> None:
    emit("STATUS", text)


def progress(percent: float) -> None:
    emit("PROGRESS", f"{max(0.0, min(100.0, percent)):.1f}")


def error(text: str) -> None:
    emit("ERROR", text)


def log(text: str) -> None:
    print(text, flush=True)


def _on_sigterm(signum, frame):  # noqa: ARG001
    raise Cancelled()


def extend_path() -> None:
    current = os.environ.get("PATH", "").split(os.pathsep)
    for extra in EXTRA_PATHS:
        if extra not in current and Path(extra).is_dir():
            current.append(extra)
    os.environ["PATH"] = os.pathsep.join(p for p in current if p)


# ---------------------------------------------------------------------------
# Dependency checks
# ---------------------------------------------------------------------------

def missing_tools() -> list[str]:
    return [tool for tool in ("ffmpeg", "MP4Box") if shutil.which(tool) is None]


def check_python_packages() -> str | None:
    """Returns an error message if demucs can't be imported, else None."""
    if sys.version_info < MIN_PYTHON:
        return (f"Python {MIN_PYTHON[0]}.{MIN_PYTHON[1]}+ is required, "
                f"but this is Python {sys.version.split()[0]} ({sys.executable}).")
    try:
        import demucs.api  # noqa: F401
    except Exception as e:  # noqa: BLE001 - any import failure means "not usable"
        return (f"Demucs is not usable with {sys.executable}: {e}. "
                "Run the one-time STEM Creator setup again.")
    return None


def run_check() -> int:
    extend_path()
    problem = check_python_packages()
    if problem:
        error(problem)
        return EXIT_MISSING_PYTHON_PACKAGES
    tools = missing_tools()
    if tools:
        error(f"Missing program(s): {', '.join(tools)}. "
              "Install them with:  brew install ffmpeg gpac")
        return EXIT_MISSING_TOOLS
    status("STEM Creator is ready.")
    return EXIT_OK


# ---------------------------------------------------------------------------
# One-time setup: create a venv and install Demucs into it
# ---------------------------------------------------------------------------

def _run_streaming(cmd: list[str], progress_from: float, progress_to: float,
                   expected_lines: int = 60) -> int:
    """Run a command, forwarding its output as log lines and advancing the
    progress bar a little for every line printed."""
    proc = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                            text=True, bufsize=1)
    lines = 0
    try:
        assert proc.stdout is not None
        for line in proc.stdout:
            line = line.rstrip()
            if line:
                log(line)
            lines += 1
            fraction = min(1.0, lines / expected_lines)
            progress(progress_from + (progress_to - progress_from) * fraction)
        return proc.wait()
    except Cancelled:
        proc.terminate()
        proc.wait()
        raise


def run_setup(venv_dir: str) -> int:
    if sys.version_info < MIN_PYTHON:
        error(f"Python {MIN_PYTHON[0]}.{MIN_PYTHON[1]} or newer is needed for the setup, "
              f"but {sys.executable} is Python {sys.version.split()[0]}. "
              "Install a newer Python from python.org or with:  brew install python")
        return EXIT_FAILURE

    venv_path = Path(venv_dir).expanduser()
    status(f"Creating Python environment in {venv_path} ...")
    progress(2)
    try:
        venv_path.parent.mkdir(parents=True, exist_ok=True)
        venv.EnvBuilder(with_pip=True, clear=False, upgrade_deps=False).create(venv_path)
    except Exception as e:  # noqa: BLE001
        error(f"Could not create the Python environment: {e}")
        return EXIT_FAILURE

    venv_python = venv_path / ("Scripts/python.exe" if os.name == "nt" else "bin/python3")
    if not venv_python.exists():
        error(f"The Python environment was created, but {venv_python} is missing.")
        return EXIT_FAILURE

    status("Updating pip ...")
    progress(8)
    _run_streaming([str(venv_python), "-m", "pip", "install", "--upgrade", "pip"],
                   8, 12, expected_lines=8)

    status("Downloading and installing Demucs + PyTorch (about 1 GB, this takes a while) ...")
    # numpy is listed explicitly: demucs 4.1 only declares it as a dependency
    # on Intel Macs, but it needs it everywhere.
    rc = _run_streaming(
        [str(venv_python), "-m", "pip", "install", "--upgrade", "demucs", "numpy"],
        12, 85, expected_lines=70)
    if rc != 0:
        error("Installing Demucs failed (see log). Check your internet connection and try again.")
        return EXIT_FAILURE

    status("Downloading the AI model (first time only) ...")
    progress(86)
    rc = _run_streaming(
        [str(venv_python), str(Path(__file__).resolve()), "--prefetch-model", "htdemucs"],
        86, 99, expected_lines=10)
    if rc != 0:
        error("Demucs was installed, but loading the AI model failed (see log).")
        return EXIT_FAILURE

    progress(100)
    status("Setup complete.")
    emit("RESULT", str(venv_python))
    return EXIT_OK


def run_prefetch_model(model: str) -> int:
    problem = check_python_packages()
    if problem:
        error(problem)
        return EXIT_MISSING_PYTHON_PACKAGES
    from demucs.pretrained import get_model
    get_model(model)
    log(f"Model '{model}' is ready.")
    return EXIT_OK


# ---------------------------------------------------------------------------
# Separation + STEM packaging
# ---------------------------------------------------------------------------

def pick_device(requested: str) -> str:
    import torch
    if requested != "auto":
        return requested
    if torch.cuda.is_available():
        return "cuda"
    mps = getattr(torch.backends, "mps", None)
    if mps is not None and mps.is_available():
        return "mps"
    return "cpu"


def separate(input_file: Path, tmp: Path, model: str, device: str) -> dict[str, Path]:
    """Runs Demucs and writes mixdown + stems as float wav files into tmp.
    Returns {"mix": path, "drums": path, ...}. Maps to 3..85 % progress."""
    from demucs.api import Separator, save_audio

    state = {"best": 0.0}

    def on_chunk(info: dict) -> None:
        length = max(1, int(info.get("audio_length") or 1))
        models = max(1, int(info.get("models") or 1))
        done = info.get("segment_offset", 0) / length
        if info.get("state") == "end":
            # The offset is the *start* of the chunk; count a finished chunk
            # as a bit further along so the bar keeps moving.
            done = min(1.0, done + 0.02)
        fraction = (info.get("model_idx_in_bag", 0) + done) / models
        if fraction > state["best"]:
            state["best"] = fraction
            progress(8 + 77 * fraction)

    status("Loading the AI model ...")
    progress(3)
    separator = Separator(model=model, device=device, progress=False, callback=on_chunk)

    status(f"Separating drums, bass, melody and vocals (AI on {device.upper()}) ...")
    progress(8)
    origin, stems = separator.separate_audio_file(input_file)

    missing = [s["source"] for s in STEM_SPEC if s["source"] not in stems]
    if missing:
        raise RuntimeError(f"Model '{model}' did not produce the stem(s): {', '.join(missing)}")

    status("Saving separated audio ...")
    out = {"mix": tmp / "mix.wav"}
    # Float wav with no per-stem rescaling, so the stems keep their true
    # relative levels and still add up to the original mix.
    save_audio(origin, out["mix"], samplerate=separator.samplerate,
               clip="none", as_float=True)
    for spec in STEM_SPEC:
        path = tmp / f"{spec['source']}.wav"
        save_audio(stems[spec["source"]], path, samplerate=separator.samplerate,
                   clip="none", as_float=True)
        out[spec["source"]] = path
    progress(86)
    return out


def run_tool(cmd: list[str], what: str) -> None:
    result = subprocess.run(cmd, capture_output=True, text=True)
    if result.returncode != 0:
        log(result.stdout[-2000:])
        log(result.stderr[-3000:])
        raise RuntimeError(f"{what} failed (exit code {result.returncode}). See log for details.")


def encode_aac(src_wav: Path, dst_m4a: Path) -> None:
    run_tool(["ffmpeg", "-nostdin", "-y", "-loglevel", "error", "-i", str(src_wav),
              "-c:a", "aac", "-b:a", AAC_BITRATE, "-ar", str(SAMPLE_RATE), "-ac", "2",
              str(dst_m4a)],
             f"Encoding {src_wav.name}")


def extract_cover(input_file: Path, tmp: Path) -> Path | None:
    """Extracts embedded cover art from the source file, if any."""
    cover = tmp / "cover.jpg"
    result = subprocess.run(
        ["ffmpeg", "-nostdin", "-y", "-loglevel", "error", "-i", str(input_file),
         "-an", "-map", "0:v:0", "-frames:v", "1", "-c:v", "mjpeg", str(cover)],
        capture_output=True, text=True)
    if result.returncode == 0 and cover.exists() and cover.stat().st_size > 0:
        return cover
    return None


def build_stem_file(input_file: Path, wavs: dict[str, Path], tmp: Path) -> Path:
    """Encodes and muxes everything into tmp/out.stem.mp4. Maps to 86..99 %."""
    status("Encoding the STEM tracks ...")
    order = ["mix"] + [s["source"] for s in STEM_SPEC]
    m4as = []
    for i, name in enumerate(order):
        dst = tmp / f"{i}_{name}.m4a"
        encode_aac(wavs[name], dst)
        m4as.append(dst)
        progress(86 + 9 * (i + 1) / len(order))

    status("Packaging the STEM file ...")
    metadata = {
        "version": 1,
        "mastering_dsp": {
            "compressor": {
                "enabled": False,
                "input_gain": 0, "output_gain": 0, "threshold": -2.4,
                "dry_wet": 100, "attack": 0.001, "release": 0.2,
                "ratio": 1.5, "hp_cutoff": 50,
            },
            "limiter": {
                "enabled": False,
                "threshold": 0.0, "ceiling": -0.35, "release": 0.05,
            },
        },
        "stems": [{"name": s["name"], "color": s["color"]} for s in STEM_SPEC],
    }
    metadata_path = tmp / "stem_metadata.json"
    metadata_path.write_text(json.dumps(metadata, indent=2))

    # 1. ffmpeg: put all 5 AAC tracks into one MP4 and copy the song's tags
    #    (title, artist, album, ...) from the source file.
    muxed = tmp / "muxed.mp4"
    cmd = ["ffmpeg", "-nostdin", "-y", "-loglevel", "error"]
    for m4a in m4as:
        cmd += ["-i", str(m4a)]
    cmd += ["-i", str(input_file)]
    for i in range(len(m4as)):
        cmd += ["-map", f"{i}:a:0"]
    cmd += ["-c", "copy", "-map_metadata", str(len(m4as)), "-map_chapters", "-1"]
    cmd += ["-disposition:a:0", "default"]
    for i in range(1, len(m4as)):
        cmd += [f"-disposition:a:{i}", "0"]
    cmd += ["-f", "mp4", str(muxed)]
    run_tool(cmd, "Muxing the STEM tracks")

    # 2. MP4Box: disable the 4 stem tracks, add the "stem" metadata box and the
    #    cover art. (ffmpeg can't write the stem box.) The file is edited
    #    rather than re-imported so the tags from step 1 are kept.
    out = tmp / "out.stem.mp4"
    cmd = ["MP4Box", "-quiet"]
    for track in (2, 3, 4, 5):
        cmd += ["-disable", str(track)]
    cmd += ["-udta", f"0:type=stem:src={metadata_path}"]
    cover = extract_cover(input_file, tmp)
    if cover is not None:
        cmd += ["-itags", f"cover={cover}"]
    cmd += [str(muxed), "-out", str(out)]
    run_tool(cmd, "MP4Box")
    progress(99)
    return out


def run_create(input_file: Path, output_file: Path, model: str, device: str) -> int:
    extend_path()

    if not input_file.is_file():
        error(f"Song file not found: {input_file}")
        return EXIT_FAILURE
    if model not in SUPPORTED_MODELS:
        error(f"Model '{model}' can't make a STEM file. Use one of: {', '.join(SUPPORTED_MODELS)}")
        return EXIT_FAILURE

    problem = check_python_packages()
    if problem:
        error(problem)
        return EXIT_MISSING_PYTHON_PACKAGES
    tools = missing_tools()
    if tools:
        error(f"Missing program(s): {', '.join(tools)}. "
              "Install them with:  brew install ffmpeg gpac")
        return EXIT_MISSING_TOOLS

    progress(1)
    status(f"Preparing {input_file.name} ...")
    with tempfile.TemporaryDirectory(prefix="mixxx-stem-") as tmp_name:
        tmp = Path(tmp_name)
        actual_device = pick_device(device)
        try:
            wavs = separate(input_file, tmp, model, actual_device)
        except Cancelled:
            raise
        except Exception as e:  # noqa: BLE001
            if actual_device == "cpu":
                raise
            # Some PyTorch builds don't support every operation on the GPU.
            log(f"Separation on {actual_device} failed ({e}); retrying on the CPU.")
            wavs = separate(input_file, tmp, model, "cpu")

        stem_file = build_stem_file(input_file, wavs, tmp)

        output_file.parent.mkdir(parents=True, exist_ok=True)
        # Copy to a temporary name next to the destination first, then rename,
        # so a half-written file never shows up under the final name.
        partial = output_file.with_name(output_file.name + ".part")
        try:
            shutil.copyfile(stem_file, partial)
            os.replace(partial, output_file)
        finally:
            partial.unlink(missing_ok=True)

    progress(100)
    status("Done.")
    emit("RESULT", str(output_file))
    return EXIT_OK


def main() -> int:
    signal.signal(signal.SIGTERM, _on_sigterm)
    parser = argparse.ArgumentParser(
        description="Create a single .stem.mp4 STEM file from a song (Mixxx STEM Creator).")
    parser.add_argument("input", nargs="?", help="Song to convert")
    parser.add_argument("-o", "--output", help="Path of the .stem.mp4 to create")
    parser.add_argument("--model", default="htdemucs", choices=SUPPORTED_MODELS,
                        help="Demucs model (default: htdemucs; htdemucs_ft is ~4x slower "
                             "but a bit cleaner)")
    parser.add_argument("--device", default="auto", choices=["auto", "cpu", "mps", "cuda"],
                        help="Where to run the AI (default: auto)")
    parser.add_argument("--setup", metavar="VENV_DIR",
                        help="Create a Python environment with Demucs in VENV_DIR")
    parser.add_argument("--check", action="store_true",
                        help="Check that all requirements are installed")
    parser.add_argument("--prefetch-model", metavar="MODEL", help=argparse.SUPPRESS)
    args = parser.parse_args()

    try:
        if args.setup:
            return run_setup(args.setup)
        if args.check:
            return run_check()
        if args.prefetch_model:
            return run_prefetch_model(args.prefetch_model)
        if not args.input or not args.output:
            parser.error("a song and -o/--output are required")
        return run_create(Path(args.input).expanduser().resolve(),
                          Path(args.output).expanduser().resolve(),
                          args.model, args.device)
    except (Cancelled, KeyboardInterrupt):
        error("Cancelled.")
        return EXIT_CANCELLED
    except Exception as e:  # noqa: BLE001
        error(str(e))
        return EXIT_FAILURE


if __name__ == "__main__":
    sys.exit(main())

# [AI-generated end]

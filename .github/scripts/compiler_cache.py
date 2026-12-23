"""Hash-pinned Windows sccache provisioning and build-parallelism helpers."""

import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import urllib.request
import zipfile

SCCACHE_VERSION = "0.21.0"
SCCACHE_WINDOWS_ARCHIVE = f"sccache-v{SCCACHE_VERSION}-x86_64-pc-windows-msvc.zip"
SCCACHE_WINDOWS_URL = (
    f"https://github.com/mozilla/sccache/releases/download/"
    f"v{SCCACHE_VERSION}/{SCCACHE_WINDOWS_ARCHIVE}"
)
SCCACHE_WINDOWS_SHA256 = "1a2b19e68170ce500784a9d252c2a63eeca37fe5649bccb6a6bc681072241a34"
DEFAULT_BUILD_PARALLEL = 4
DEFAULT_CACHE_SIZE = "4G"


def build_parallelism(env=None, *, default=DEFAULT_BUILD_PARALLEL):
    """Return a positive build concurrency from CMAKE_BUILD_PARALLEL_LEVEL or default."""
    source = os.environ if env is None else env
    raw = source.get("CMAKE_BUILD_PARALLEL_LEVEL", "").strip()
    if not raw:
        return default
    if not raw.isdigit() or int(raw) < 1:
        raise ValueError(f"CMAKE_BUILD_PARALLEL_LEVEL must be a positive integer, got {raw!r}")
    return int(raw)


def _sha256_file(path):
    with Path(path).open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def extract_windows_sccache(archive, destination):
    """Extract the single sccache.exe entry from a verified release zip."""
    destination = Path(destination)
    destination.mkdir(parents=True, exist_ok=True)
    target = destination / "sccache.exe"
    with zipfile.ZipFile(archive) as bundle:
        members = [
            info for info in bundle.infolist()
            if not info.is_dir() and Path(info.filename).name == "sccache.exe"
        ]
        if len(members) != 1:
            raise ValueError(
                f"sccache archive must contain exactly one sccache.exe, found {len(members)}"
            )
        with bundle.open(members[0]) as source, target.open("wb") as output:
            shutil.copyfileobj(source, output, 1024 * 1024)
    return target


def provision_windows_sccache(destination, *, opener=None, timeout=60):
    """Download, verify SHA-256, and extract the pinned Windows x64 sccache binary."""
    destination = Path(destination)
    destination.mkdir(parents=True, exist_ok=True)
    fetch = urllib.request.urlopen if opener is None else opener
    with tempfile.TemporaryDirectory(prefix="sccache-dl-", dir=destination) as temp:
        archive = Path(temp) / SCCACHE_WINDOWS_ARCHIVE
        print(f"Downloading pinned sccache {SCCACHE_VERSION}: {SCCACHE_WINDOWS_ARCHIVE}", flush=True)
        with fetch(SCCACHE_WINDOWS_URL, timeout=timeout) as response, archive.open("wb") as output:
            shutil.copyfileobj(response, output, 1024 * 1024)
        digest = _sha256_file(archive)
        if digest != SCCACHE_WINDOWS_SHA256:
            raise ValueError(
                f"Unexpected SHA-256 for {SCCACHE_WINDOWS_ARCHIVE}: {digest}"
            )
        return extract_windows_sccache(archive, destination)


def sccache_env(base_env, *, cache_dir, cache_size=DEFAULT_CACHE_SIZE):
    """Return a copy of base_env configured for deterministic local disk sccache."""
    cache_path = Path(cache_dir)
    cache_path.mkdir(parents=True, exist_ok=True)
    env = dict(base_env)
    env["SCCACHE_DIR"] = str(cache_path)
    env["SCCACHE_CACHE_SIZE"] = cache_size
    # Classic preprocessed hashing avoids stale direct-mode path issues on MSVC.
    env["SCCACHE_DIRECT"] = "0"
    # Fall back to local compilation if the daemon hits an I/O error.
    env["SCCACHE_IGNORE_SERVER_IO_ERROR"] = "1"
    # Keep stats alive across long test phases until report_and_stop() shuts it down.
    env["SCCACHE_IDLE_TIMEOUT"] = "1800"
    return env


def cmake_launcher_args(sccache_path):
    """Return CMake compiler launcher options when sccache is enabled."""
    if sccache_path is None:
        return ()
    launcher = Path(sccache_path).as_posix()
    return (
        f"-DCMAKE_C_COMPILER_LAUNCHER={launcher}",
        f"-DCMAKE_CXX_COMPILER_LAUNCHER={launcher}",
    )


def setup_best_effort(cache_dir, base_env, *, bin_dir, cache_size=DEFAULT_CACHE_SIZE,
                      opener=None, runner=None):
    """Provision sccache best-effort; never fail validation if caching is unavailable."""
    execute = subprocess.run if runner is None else runner
    try:
        binary = provision_windows_sccache(bin_dir, opener=opener)
        execute(
            (str(binary), "--version"), check=True, text=True, encoding="utf-8",
            errors="replace", timeout=30,
        )
        env = sccache_env(base_env, cache_dir=cache_dir, cache_size=cache_size)
        # Ensure any previous daemon does not ignore the fresh SCCACHE_* environment.
        execute(
            (str(binary), "--stop-server"), check=False, env=env,
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=30,
        )
        print(f"sccache {SCCACHE_VERSION} ready: {binary} (cache {cache_dir})", flush=True)
        return binary, env
    except Exception as error:
        print(
            f"::warning::sccache unavailable ({error}); continuing without compiler cache",
            flush=True,
        )
        return None, dict(base_env)


def report_and_stop(sccache_path, env, *, label="Windows RHI", summary_path=None, runner=None):
    """Print sccache statistics, optionally record them in GITHUB_STEP_SUMMARY, and stop the server."""
    if sccache_path is None:
        return
    execute = subprocess.run if runner is None else runner
    try:
        stats = execute(
            (str(sccache_path), "--show-stats"), check=False, env=env, text=True,
            encoding="utf-8", errors="replace", stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT, timeout=30,
        )
        output = (stats.stdout or "").strip()
        if output:
            print(output, flush=True)
            target = env.get("GITHUB_STEP_SUMMARY") if summary_path is None else summary_path
            if target:
                with Path(target).open("a", encoding="utf-8") as stream:
                    stream.write(f"## sccache statistics ({label})\n\n```text\n{output}\n```\n")
    except Exception as error:
        print(f"::warning::Failed to read sccache statistics ({error})", flush=True)
    finally:
        try:
            execute(
                (str(sccache_path), "--stop-server"), check=False, env=env,
                stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=30,
            )
        except Exception as error:
            print(f"::warning::Failed to stop sccache server ({error})", flush=True)

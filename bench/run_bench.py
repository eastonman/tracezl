#!/usr/bin/env python3
"""Benchmark harness for tracezl.

Subcommands:

* ``run``       Benchmarks tracezl (and optional external baselines) over
                ChampSim traces.  Traces may be raw ``.trace`` files or
                ``.xz`` compressed files.  An aligned ``--size-mb`` subset is
                cut out (with an optional ``--skip-mb`` offset) and staged in
                ``/dev/shm`` (or ``--scratch-dir``) so measurements are not
                dominated by disk I/O.
* ``knockout``  Field-Knockout profiler.  Compresses the original trace and
                seven mutated copies where one ChampSim 64-byte record field is
                zeroed out.  The compressed-size reduction bounds the benefit
                of an ideal field-aware encoding.
* ``diff``      Compares two saved JSON result files and renders a Markdown
                regression table, flagging single-threaded decompression below
                a configurable MiB/s threshold.

ChampSim record layout (64 bytes, little-endian):

    offset  size  field
    0       8     ip
    8       1     is_branch
    9       1     branch_taken
    10      2     dest_regs
    12      4     src_regs
    16      16    dest_mem
    32      32    src_mem

tracezl command lines emulated:

    tracezl compress   <in> <out> <config> -s <chunk_size> -t <threads> -q
    tracezl decompress <in> <out>          -t <threads>         -q
    tracezl decompress -c <in>             -t <threads>         -q

The decompression paths never receive any configuration or sidecar; the
harness deletes any sidecar produced by ``compress`` before running the
decompress measurements so a self-contained compressed payload is verified.

Only the Python standard library is used.
"""

import argparse
import atexit
import csv
import datetime
import hashlib
import json
import os
import platform
import shlex
import shutil
import signal
import socket
import statistics
import subprocess
import sys
import tempfile
import threading
import time

MIB = 1 << 20
RECORD_BYTES = 64
STREAM_TRIGGER = "1T"

SUPPORTED_BASELINES = {"xz", "zstd", "lz4", "gzip"}

CHAMPSIM_FIELDS = (
    ("ip", 0, 8),
    ("is_branch", 8, 1),
    ("branch_taken", 9, 1),
    ("dest_regs", 10, 2),
    ("src_regs", 12, 4),
    ("dest_mem", 16, 16),
    ("src_mem", 32, 32),
)

# ---------------------------------------------------------------------------
# Cleanup registry (per-invocation temp dirs removed on exit / signal)
# ---------------------------------------------------------------------------

_CLEANUP_PATHS = []
_CLEANUP_LOCK = threading.Lock()


def _register_cleanup(path):
    with _CLEANUP_LOCK:
        _CLEANUP_PATHS.append(path)


def _unregister_cleanup(path):
    with _CLEANUP_LOCK:
        try:
            _CLEANUP_PATHS.remove(path)
        except ValueError:
            pass


def _cleanup_all():
    with _CLEANUP_LOCK:
        paths = list(_CLEANUP_PATHS)
        _CLEANUP_PATHS.clear()
    for path in paths:
        try:
            if os.path.isdir(path):
                shutil.rmtree(path, ignore_errors=True)
            else:
                os.remove(path)
        except OSError:
            pass


def _install_cleanup_handlers():
    atexit.register(_cleanup_all)

    def _handler(signum, frame):
        _cleanup_all()
        try:
            signal.signal(signum, signal.SIG_DFL)
        except (ValueError, OSError):
            pass
        try:
            os.kill(os.getpid(), signum)
        except OSError:
            pass

    for sig in (signal.SIGINT, signal.SIGTERM):
        try:
            signal.signal(sig, _handler)
        except (ValueError, OSError):
            pass


# ---------------------------------------------------------------------------
# Low level helpers
# ---------------------------------------------------------------------------


def _exit_code(status):
    if status is None:
        return -1
    if hasattr(os, "waitstatus_to_exitcode"):
        try:
            return os.waitstatus_to_exitcode(status)
        except (ValueError, OSError):
            return -1
    if os.WIFEXITED(status):
        return os.WEXITSTATUS(status)
    if os.WIFSIGNALED(status):
        return -os.WTERMSIG(status)
    return -1


def _flush_std():
    try:
        sys.stdout.flush()
    except Exception:
        pass
    try:
        sys.stderr.flush()
    except Exception:
        pass


def _kill_child(pid, pidfd):
    """Kill a child created with start_new_session=True (pgid == pid)."""
    if pidfd is not None and hasattr(signal, "pidfd_send_signal"):
        try:
            signal.pidfd_send_signal(pidfd, signal.SIGKILL)
            return
        except (OSError, ProcessLookupError):
            pass
    try:
        os.killpg(pid, signal.SIGKILL)
        return
    except (ProcessLookupError, PermissionError, OSError):
        pass
    try:
        os.kill(pid, signal.SIGKILL)
    except (ProcessLookupError, PermissionError, OSError):
        pass


def _wait4_raw(pid, timeout):
    """Wait for ``pid`` via wait4 with optional timeout.

    Returns ``(raw_status, rusage, timed_out)``.  Uses ``os.pidfd_open`` when
    available so the timeout kill cannot race a reclaimed PID.
    """
    result = {"status": None, "rusage": None, "error": None}
    done = threading.Event()

    def _waiter():
        try:
            _, status, rusage = os.wait4(pid, 0)
            result["status"] = status
            result["rusage"] = rusage
        except ChildProcessError:
            result["status"] = 0
        except OSError as exc:
            result["error"] = exc
        finally:
            done.set()

    thread = threading.Thread(target=_waiter, daemon=True)
    thread.start()

    timed_out = False
    if timeout is not None:
        pidfd = None
        if hasattr(os, "pidfd_open"):
            try:
                pidfd = os.pidfd_open(pid)
            except OSError:
                pidfd = None
        if pidfd is not None:
            import select

            poller = select.poll()
            poller.register(pidfd, select.POLLIN)
            events = poller.poll(int(timeout * 1000))
            if not events:
                timed_out = True
                _kill_child(pid, pidfd)
            try:
                os.close(pidfd)
            except OSError:
                pass
        else:
            if not done.wait(timeout):
                timed_out = True
                _kill_child(pid, None)

    thread.join(timeout=30.0)
    if thread.is_alive():
        _kill_child(pid, None)
        thread.join(timeout=5.0)
    if thread.is_alive() and result["error"] is None:
        result["error"] = RuntimeError(f"timed out reaping pid {pid}")

    if result["error"] is not None:
        print(f"[error] wait4 for pid {pid}: {result['error']}", file=sys.stderr)
        return None, None, timed_out

    return result["status"], result["rusage"], timed_out


def run_process(cmd, stdout_path=None, stderr_path=None, timeout=None):
    """Run ``cmd`` to completion; return exit code, wall time and rusage.

    ``stdout_path``/``stderr_path`` are optional files; absent streams go to
    ``/dev/null``.  ``timeout`` (seconds) kills the child if exceeded.
    """
    out_handle = None
    err_handle = None
    try:
        if stdout_path:
            out_handle = open(stdout_path, "wb")
            stdout_arg = out_handle
        else:
            stdout_arg = subprocess.DEVNULL

        if stderr_path:
            err_handle = open(stderr_path, "wb")
            stderr_arg = err_handle
        else:
            stderr_arg = subprocess.DEVNULL

        _flush_std()
        start = time.monotonic()
        try:
            proc = subprocess.Popen(
                cmd,
                stdin=subprocess.DEVNULL,
                stdout=stdout_arg,
                stderr=stderr_arg,
                start_new_session=True,
            )
        except OSError as exc:
            return {
                "exit_code": 127,
                "rusage": None,
                "wall_s": 0.0,
                "timed_out": False,
                "error": str(exc),
            }

        if out_handle is not None:
            out_handle.close()
            out_handle = None
        if err_handle is not None:
            err_handle.close()
            err_handle = None

        status, rusage, timed_out = _wait4_raw(proc.pid, timeout)
        exit_code = _exit_code(status)
        proc.returncode = exit_code
        end = time.monotonic()
        return {
            "exit_code": exit_code,
            "rusage": rusage,
            "wall_s": end - start,
            "timed_out": timed_out,
        }
    finally:
        for handle in (out_handle, err_handle):
            if handle is not None:
                try:
                    handle.close()
                except OSError:
                    pass


def run_streaming(cmd, stderr_path=None, timeout=None, verify=False):
    """Run ``cmd``, draining stdout to a pipe.

    In ``verify`` mode the drain also computes a SHA-256 of the byte stream;
    otherwise the drain simply counts bytes, keeping the timed loop free of
    Python hashing overhead.  Wall time is measured after both the child is
    reaped and the drain thread has observed EOF.
    """
    err_handle = None
    try:
        if stderr_path:
            err_handle = open(stderr_path, "wb")
            stderr_arg = err_handle
        else:
            stderr_arg = subprocess.DEVNULL

        _flush_std()
        start = time.monotonic()
        try:
            proc = subprocess.Popen(
                cmd,
                stdin=subprocess.DEVNULL,
                stdout=subprocess.PIPE,
                stderr=stderr_arg,
                start_new_session=True,
            )
        except OSError as exc:
            return {
                "exit_code": 127,
                "rusage": None,
                "wall_s": 0.0,
                "timed_out": False,
                "sha256": None,
                "bytes": 0,
                "error": str(exc),
            }

        if err_handle is not None:
            err_handle.close()
            err_handle = None

        state = {"sha": None, "bytes": 0}

        def _drain():
            total = 0
            hasher = hashlib.sha256() if verify else None
            try:
                stream = proc.stdout
                while True:
                    chunk = stream.read(1 << 20)
                    if not chunk:
                        break
                    total += len(chunk)
                    if hasher is not None:
                        hasher.update(chunk)
            except (ValueError, OSError):
                pass
            finally:
                state["bytes"] = total
                if hasher is not None:
                    state["sha"] = hasher.hexdigest()

        drain_thread = threading.Thread(target=_drain, daemon=True)
        drain_thread.start()

        status, rusage, timed_out = _wait4_raw(proc.pid, timeout)
        exit_code = _exit_code(status)
        proc.returncode = exit_code

        drain_thread.join(timeout=15.0)
        if drain_thread.is_alive():
            try:
                proc.stdout.close()
            except OSError:
                pass
            drain_thread.join(timeout=5.0)

        try:
            proc.stdout.close()
        except OSError:
            pass

        end = time.monotonic()
        return {
            "exit_code": exit_code,
            "rusage": rusage,
            "wall_s": end - start,
            "timed_out": timed_out,
            "sha256": state["sha"],
            "bytes": state["bytes"],
        }
    finally:
        if err_handle is not None:
            try:
                err_handle.close()
            except OSError:
                pass


def maybe_pin(cmd, pin_cpu):
    if pin_cpu is None:
        return cmd
    return ["taskset", "-c", str(pin_cpu)] + list(cmd)


def sha256_file(path, chunk_size=1 << 20):
    hasher = hashlib.sha256()
    with open(path, "rb") as stream:
        while True:
            chunk = stream.read(chunk_size)
            if not chunk:
                break
            hasher.update(chunk)
    return hasher.hexdigest()


def throughput(num_bytes, wall_s):
    if not wall_s or wall_s <= 0:
        return 0.0
    return num_bytes / wall_s / MIB


def rusage_kb(result):
    rusage = result.get("rusage")
    if rusage is None:
        return 0
    raw = rusage.ru_maxrss
    if platform.system() == "Darwin":
        return raw // 1024
    return raw


def median_range(values):
    if not values:
        return None, None, None
    return statistics.median(values), min(values), max(values)


def read_tail(path, max_bytes=2000):
    try:
        with open(path, "rb") as stream:
            stream.seek(0, os.SEEK_END)
            size = stream.tell()
            stream.seek(max(0, size - max_bytes))
            return stream.read().decode("utf-8", "replace").strip()
    except OSError:
        return ""


def require_ok(result, label, name, err_path):
    if result.get("error"):
        raise RuntimeError(f"{label} could not run for {name}: {result['error']}")
    if result.get("timed_out"):
        tail = read_tail(err_path)
        raise RuntimeError(f"{label} timed out for {name}; stderr: {tail}")
    if result.get("exit_code", 0) != 0:
        tail = read_tail(err_path)
        raise RuntimeError(
            f"{label} failed (exit {result.get('exit_code')}) for {name}; stderr: {tail}"
        )


def _capture(cmd, timeout=15):
    try:
        proc = subprocess.run(
            cmd,
            stdin=subprocess.DEVNULL,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            timeout=timeout,
        )
    except (OSError, subprocess.SubprocessError):
        return None
    if proc.returncode != 0:
        return None
    text = (proc.stdout or b"").decode("utf-8", "replace").strip()
    return text or None


# ---------------------------------------------------------------------------
# Trace discovery and subset extraction
# ---------------------------------------------------------------------------


def discover_traces(paths):
    found = []
    seen = set()
    for path in paths:
        if os.path.isdir(path):
            for name in sorted(os.listdir(path)):
                full = os.path.join(path, name)
                if os.path.isfile(full) and (
                    name.endswith(".trace") or name.endswith(".xz")
                ):
                    real = os.path.realpath(full)
                    if real not in seen:
                        seen.add(real)
                        found.append(full)
        elif os.path.isfile(path):
            real = os.path.realpath(path)
            if real not in seen:
                seen.add(real)
                found.append(path)
        else:
            print(f"[warn] path not found: {path}", file=sys.stderr)
    return found


def _import_lzma():
    try:
        import lzma  # noqa: WPS433 (lazy import)
    except ImportError as exc:
        raise RuntimeError(f"lzma module unavailable: {exc}")
    return lzma


def _copy_n(src, dst, nbytes):
    written = 0
    remaining = nbytes
    while remaining > 0:
        chunk = src.read(min(remaining, 1 << 20))
        if not chunk:
            break
        dst.write(chunk)
        written += len(chunk)
        remaining -= len(chunk)
    return written


def _skip_n(src, nbytes):
    remaining = nbytes
    while remaining > 0:
        chunk = src.read(min(remaining, 1 << 20))
        if not chunk:
            break
        remaining -= len(chunk)
    return nbytes - remaining


def extract_subset(path, size_mb, skip_mb, dest):
    """Copy an aligned ``size_mb`` MiB window starting at ``skip_mb`` MiB."""
    target = size_mb * MIB
    skip_bytes = skip_mb * MIB

    if path.endswith(".xz"):
        lzma = _import_lzma()
        try:
            with lzma.open(path, "rb") as stream:
                try:
                    stream.seek(skip_bytes)
                    with open(dest, "wb") as out:
                        return _copy_n(stream, out, target)
                except (OSError, ValueError, EOFError, lzma.LZMAError):
                    pass
        except lzma.LZMAError as exc:
            raise RuntimeError(f"failed to decode {path}: {exc}")
        # Fallback: reopen and skip linearly.
        with lzma.open(path, "rb") as stream:
            _skip_n(stream, skip_bytes)
            with open(dest, "wb") as out:
                return _copy_n(stream, out, target)

    with open(path, "rb") as stream:
        if skip_bytes:
            stream.seek(skip_bytes)
        with open(dest, "wb") as out:
            return _copy_n(stream, out, target)


def _truncate_to_aligned(path, actual_bytes):
    if actual_bytes % RECORD_BYTES == 0:
        return actual_bytes
    aligned = (actual_bytes // RECORD_BYTES) * RECORD_BYTES
    print(
        f"[warn] subset size {actual_bytes} not aligned to {RECORD_BYTES}; "
        f"truncating to {aligned}",
        file=sys.stderr,
    )
    with open(path, "r+b") as stream:
        stream.truncate(aligned)
    return aligned


# ---------------------------------------------------------------------------
# Command builders
# ---------------------------------------------------------------------------


def make_tracezl_builders(binary, chunk_size, threads, compress_extra, decompress_extra, config_file=None):
    """Build tracezl command builders matching its exact CLI."""

    def compress(inp, out):
        cfg = config_file if config_file else (out + ".config")
        cmd = [
            binary,
            "compress",
            inp,
            out,
            cfg,
            "-s",
            str(chunk_size),
            "-t",
            str(threads),
            "-q",
        ]
        cmd += list(compress_extra)
        return cmd, None

    def decompress_file(comp, out):
        cmd = [binary, "decompress", comp, out, "-t", str(threads), "-q"]
        cmd += list(decompress_extra)
        return cmd, None

    def decompress_stream(comp):
        cmd = [binary, "decompress", "-c", comp, "-t", str(threads), "-q"]
        cmd += list(decompress_extra)
        return cmd

    return {
        "compress": compress,
        "decompress_file": decompress_file,
        "decompress_stream": decompress_stream,
    }


def make_baseline_builders(name, level):
    lvl = f"-{level}"
    if name == "xz":

        def compress(inp, out):
            return ["xz", "-T1", lvl, "-c", inp], out

        def decompress_file(comp, out):
            return ["xz", "-d", "-c", comp], out

        def decompress_stream(comp):
            return ["xz", "-d", "-c", comp]

    elif name == "zstd":

        def compress(inp, out):
            return ["zstd", "-q", lvl, "-c", inp], out

        def decompress_file(comp, out):
            return ["zstd", "-q", "-d", "-c", comp], out

        def decompress_stream(comp):
            return ["zstd", "-q", "-d", "-c", comp]

    elif name == "lz4":

        def compress(inp, out):
            return ["lz4", lvl, "-c", inp], out

        def decompress_file(comp, out):
            return ["lz4", "-d", "-c", comp], out

        def decompress_stream(comp):
            return ["lz4", "-d", "-c", comp]

    elif name == "gzip":

        def compress(inp, out):
            return ["gzip", lvl, "-c", inp], out

        def decompress_file(comp, out):
            return ["gzip", "-d", "-c", comp], out

        def decompress_stream(comp):
            return ["gzip", "-d", "-c", comp]

    else:
        return None

    return {
        "compress": compress,
        "decompress_file": decompress_file,
        "decompress_stream": decompress_stream,
    }


# ---------------------------------------------------------------------------
# Measurement engine
# ---------------------------------------------------------------------------


def _list_dir_except(run_dir, keep_names):
    keep = set(keep_names)
    return [
        os.path.join(run_dir, name)
        for name in os.listdir(run_dir)
        if name not in keep
    ]


def _remove_path(path):
    try:
        os.remove(path)
    except OSError:
        pass


def bench_config(
    name,
    chunk_size,
    threads,
    builders,
    subset_path,
    input_bytes,
    input_sha,
    pin_cpu,
    runs,
    warmup,
    scratch,
    prefix,
    timeout,
    trace_name,
):
    run_dir = tempfile.mkdtemp(prefix=prefix + "_", dir=scratch)
    _register_cleanup(run_dir)

    comp_path = os.path.join(run_dir, "data.comp")
    dec_path = os.path.join(run_dir, "data.dec")
    err_path = os.path.join(run_dir, "stderr.log")

    try:
        # ---- compress ----
        comp_sizes = []

        def _fresh_compress_dir():
            for path in _list_dir_except(run_dir, {"stderr.log"}):
                _remove_path(path)

        for _ in range(warmup):
            _fresh_compress_dir()
            cmd, redir = builders["compress"](subset_path, comp_path)
            res = run_process(
                maybe_pin(cmd, pin_cpu),
                stdout_path=redir,
                stderr_path=err_path,
                timeout=timeout,
            )
            require_ok(res, "compress", name, err_path)

        comp_tps, comp_rss = [], []
        for _ in range(runs):
            _fresh_compress_dir()
            cmd, redir = builders["compress"](subset_path, comp_path)
            res = run_process(
                maybe_pin(cmd, pin_cpu),
                stdout_path=redir,
                stderr_path=err_path,
                timeout=timeout,
            )
            require_ok(res, "compress", name, err_path)
            if not os.path.exists(comp_path):
                raise RuntimeError(
                    f"compress exited 0 but did not create {comp_path}"
                )
            comp_tps.append(throughput(input_bytes, res["wall_s"]))
            comp_rss.append(rusage_kb(res))
            comp_sizes.append(os.path.getsize(comp_path))

        if len(set(comp_sizes)) > 1:
            print(
                f"[warn] {name} compressed size varied across runs: {comp_sizes}",
                file=sys.stderr,
            )
        compressed_bytes = comp_sizes[-1]

        # Remove any compress sidecar (config file or implicit extras) so the
        # decompression measurements operate on the compressed payload alone.
        for path in _list_dir_except(run_dir, {"data.comp", "stderr.log"}):
            _remove_path(path)

        # ---- decompress (file-to-file) ----
        for _ in range(warmup):
            _remove_path(dec_path)
            cmd, redir = builders["decompress_file"](comp_path, dec_path)
            res = run_process(
                maybe_pin(cmd, pin_cpu),
                stdout_path=redir,
                stderr_path=err_path,
                timeout=timeout,
            )
            require_ok(res, "decompress-file", name, err_path)

        dfile_tps, dfile_rss = [], []
        file_ok = True
        for _ in range(runs):
            _remove_path(dec_path)
            cmd, redir = builders["decompress_file"](comp_path, dec_path)
            res = run_process(
                maybe_pin(cmd, pin_cpu),
                stdout_path=redir,
                stderr_path=err_path,
                timeout=timeout,
            )
            require_ok(res, "decompress-file", name, err_path)
            if not os.path.exists(dec_path):
                raise RuntimeError(
                    f"decompress-file exited 0 but did not create {dec_path}"
                )
            dfile_tps.append(throughput(input_bytes, res["wall_s"]))
            dfile_rss.append(rusage_kb(res))
            if sha256_file(dec_path) != input_sha:
                file_ok = False

        # ---- decompress (stream, timed without hashing) ----
        for _ in range(warmup):
            cmd = builders["decompress_stream"](comp_path)
            res = run_streaming(
                maybe_pin(cmd, pin_cpu),
                stderr_path=err_path,
                timeout=timeout,
                verify=False,
            )
            require_ok(res, "decompress-stream", name, err_path)

        dstream_tps, dstream_rss = [], []
        for _ in range(runs):
            cmd = builders["decompress_stream"](comp_path)
            res = run_streaming(
                maybe_pin(cmd, pin_cpu),
                stderr_path=err_path,
                timeout=timeout,
                verify=False,
            )
            require_ok(res, "decompress-stream", name, err_path)
            dstream_tps.append(throughput(res["bytes"], res["wall_s"]))
            dstream_rss.append(rusage_kb(res))

        # Separate verification pass with SHA-256.
        cmd = builders["decompress_stream"](comp_path)
        res = run_streaming(
            maybe_pin(cmd, pin_cpu),
            stderr_path=err_path,
            timeout=timeout,
            verify=True,
        )
        require_ok(res, "decompress-stream-verify", name, err_path)
        stream_ok = res["sha256"] == input_sha and res["bytes"] == input_bytes

        n_instr = input_bytes // RECORD_BYTES
        ratio = (input_bytes / compressed_bytes) if compressed_bytes else None
        bpi = (compressed_bytes * 8.0 / n_instr) if n_instr else None
        cm, cmin, cmax = median_range(comp_tps)
        dfm, dfmin, dfmax = median_range(dfile_tps)
        dsm, dsmin, dsmax = median_range(dstream_tps)
        rss_med, rss_min, rss_max = median_range(comp_rss)
        drss_med, _, _ = median_range(dfile_rss)

        return {
            "trace": trace_name,
            "tool": name,
            "chunk_size": chunk_size,
            "threads": threads,
            "input_bytes": input_bytes,
            "compressed_bytes": compressed_bytes,
            "ratio": ratio,
            "bits_per_instruction": bpi,
            "compress_mib_s": cm,
            "compress_min_mib_s": cmin,
            "compress_max_mib_s": cmax,
            "decompress_file_mib_s": dfm,
            "decompress_file_min_mib_s": dfmin,
            "decompress_file_max_mib_s": dfmax,
            "decompress_stream_mib_s": dsm,
            "decompress_stream_min_mib_s": dsmin,
            "decompress_stream_max_mib_s": dsmax,
            "peak_rss_kb": rss_med,
            "peak_rss_min_kb": rss_min,
            "peak_rss_max_kb": rss_max,
            "decompress_peak_rss_kb": drss_med,
            "roundtrip_sha256_ok": bool(file_ok and stream_ok),
            "sha256_input": input_sha,
        }
    finally:
        _unregister_cleanup(run_dir)
        shutil.rmtree(run_dir, ignore_errors=True)


# ---------------------------------------------------------------------------
# Metadata
# ---------------------------------------------------------------------------


def gather_meta(tracezl_bin):
    return {
        "timestamp": datetime.datetime.now().astimezone().isoformat(timespec="seconds"),
        "hostname": socket.gethostname(),
        "kernel": platform.release(),
        "platform": platform.platform(),
        "python": platform.python_version(),
        "cpu_model": read_cpu_model(),
        "tracezl_version": read_tracezl_version(tracezl_bin),
        "git_commit": read_git_commit(),
    }


def read_cpu_model():
    try:
        with open("/proc/cpuinfo") as stream:
            for line in stream:
                if line.startswith("model name"):
                    return line.split(":", 1)[1].strip()
    except OSError:
        pass
    return platform.processor() or platform.machine()


def read_tracezl_version(binary):
    output = _capture([binary, "--version"])
    if not output:
        return None
    return output.splitlines()[0].strip()


def read_git_commit():
    return _capture(["git", "rev-parse", "HEAD"])


# ---------------------------------------------------------------------------
# Mapping helpers
# ---------------------------------------------------------------------------


def _parse_cpu_list(spec, target):
    for part in spec.split(","):
        part = part.strip()
        if not part:
            continue
        if "-" in part:
            try:
                lo, hi = part.split("-", 1)
                if int(lo) <= target <= int(hi):
                    return True
            except ValueError:
                continue
        else:
            try:
                if int(part) == target:
                    return True
            except ValueError:
                continue
    return False


def _cpu_allowed(cpu):
    """Return True if the current process may run on ``cpu``; None if unknown."""
    status_path = "/proc/self/status"
    if not os.path.exists(status_path):
        return None
    try:
        with open(status_path) as stream:
            for line in stream:
                if line.startswith("Cpus_allowed_list:"):
                    spec = line.split(":", 1)[1].strip()
                    return _parse_cpu_list(spec, cpu)
    except OSError:
        return None
    return None


def _taskset_available():
    return shutil.which("taskset") is not None


def _pin_is_usable(args):
    if args.no_pin:
        return False, "disabled"
    if not _taskset_available():
        return False, "taskset not available"
    allowed = _cpu_allowed(args.cpu)
    if allowed is False:
        return False, f"CPU {args.cpu} unavailable in Cpus_allowed_list"
    return True, None


# ---------------------------------------------------------------------------
# Formatting helpers
# ---------------------------------------------------------------------------


def esc(value):
    if value is None:
        return "-"
    return str(value).replace("|", "\\|")


def fnum(value, nd=2):
    if value is None:
        return "-"
    try:
        return f"{float(value):.{nd}f}"
    except (TypeError, ValueError):
        return str(value)


def fmt_transition(a, b, precision=2):
    if a is None and b is None:
        return "-"
    if a is None:
        return ("\u2192 " + fnum(b, precision)) if b is not None else "-"
    if b is None:
        return fnum(a, precision) + " \u2192"
    if a == 0:
        return f"{fnum(a, precision)} \u2192 {fnum(b, precision)}"
    delta = (b - a) / a * 100.0
    return f"{fnum(a, precision)} \u2192 {fnum(b, precision)} ({delta:+.1f}%)"


def safe_name(value):
    return "".join(ch if ch.isalnum() or ch in "._-" else "_" for ch in value)


def parse_csv_str(value):
    return [part.strip() for part in value.split(",") if part.strip()]


def parse_chunk_sizes(value):
    return parse_csv_str(value) or ["1M"]


def parse_threads(value):
    out = []
    for part in parse_csv_str(value):
        try:
            out.append(int(part))
        except ValueError:
            fail(f"invalid --threads value: {part!r}")
    return out or [1]


def parse_baselines(value):
    return [part.lower() for part in parse_csv_str(value)]


def split_extra(value):
    return shlex.split(value) if value else []


def ensure_scratch(path):
    os.makedirs(path, exist_ok=True)
    return path


def baseline_level(name, args):
    mapping = {
        "xz": args.xz_level,
        "zstd": args.zstd_level,
        "lz4": args.lz4_level,
        "gzip": args.gzip_level,
    }
    return mapping.get(name, 1)


def print_meta(meta):
    print(f"CPU    : {meta['cpu_model']}", file=sys.stderr)
    print(f"Kernel : {meta['kernel']}", file=sys.stderr)
    print(f"tracezl: {meta['tracezl_version']}", file=sys.stderr)
    print(f"git    : {meta['git_commit']}", file=sys.stderr)


def fail(message):
    print(f"[error] {message}", file=sys.stderr)
    raise SystemExit(1)


# ---------------------------------------------------------------------------
# Serialization
# ---------------------------------------------------------------------------


RUN_CSV_COLUMNS = [
    "trace",
    "tool",
    "chunk_size",
    "threads",
    "input_bytes",
    "compressed_bytes",
    "ratio",
    "bits_per_instruction",
    "compress_mib_s",
    "compress_min_mib_s",
    "compress_max_mib_s",
    "decompress_file_mib_s",
    "decompress_file_min_mib_s",
    "decompress_file_max_mib_s",
    "decompress_stream_mib_s",
    "decompress_stream_min_mib_s",
    "decompress_stream_max_mib_s",
    "peak_rss_kb",
    "decompress_peak_rss_kb",
    "roundtrip_sha256_ok",
    "sha256_input",
    "error",
]

KNOCKOUT_CSV_COLUMNS = [
    "trace",
    "field",
    "offset",
    "record_bytes",
    "compressed_bytes",
    "compression_delta",
    "savings_bits_per_instruction",
    "savings_pct_of_compressed",
]


def write_json(path, payload):
    with open(path, "w") as stream:
        json.dump(payload, stream, indent=2)
        stream.write("\n")


def _csv_value(value):
    if value is None:
        return ""
    return value


def write_run_csv(path, rows):
    with open(path, "w", newline="") as stream:
        writer = csv.writer(stream)
        writer.writerow(RUN_CSV_COLUMNS)
        for row in rows:
            writer.writerow([_csv_value(row.get(col)) for col in RUN_CSV_COLUMNS])


def write_knockout_csv(path, payload):
    with open(path, "w", newline="") as stream:
        writer = csv.writer(stream)
        writer.writerow(KNOCKOUT_CSV_COLUMNS)
        for trace_block in payload.get("traces", []):
            trace = trace_block.get("trace")
            for row in trace_block.get("fields", []):
                writer.writerow(
                    [
                        trace,
                        row.get("field"),
                        row.get("offset"),
                        row.get("record_bytes"),
                        row.get("compressed_bytes"),
                        row.get("compression_delta"),
                        row.get("savings_bits_per_instruction"),
                        row.get("savings_pct_of_compressed"),
                    ]
                )


def render_run_markdown(meta, cfg, rows):
    lines = []
    lines.append("# tracezl benchmark")
    lines.append("")
    lines.append(f"- CPU: {meta.get('cpu_model')}")
    lines.append(f"- Kernel: {meta.get('kernel')}")
    lines.append(f"- tracezl: {meta.get('tracezl_version')}")
    lines.append(f"- git: {meta.get('git_commit')}")
    lines.append(
        f"- runs: {cfg['runs']} (+{cfg['warmup']} warmup), "
        f"size: {cfg['size_mb']} MiB, skip: {cfg['skip_mb']} MiB, cpu: {cfg['cpu']}"
    )
    lines.append("")
    lines.append(
        "| Trace | Tool | Chunk | T | Ratio | b/inst | Comp MiB/s | "
        "Dec file MiB/s | Dec stream MiB/s | RSS MiB | SHA | Error |"
    )
    lines.append("|" + "---|" * 12)
    for row in rows:
        rss_mib = (row["peak_rss_kb"] / 1024.0) if row.get("peak_rss_kb") else None
        lines.append(
            "| {} | {} | {} | {} | {} | {} | {} | {} | {} | {} | {} | {} |".format(
                esc(row.get("trace")),
                esc(row.get("tool")),
                esc(row.get("chunk_size")),
                esc(row.get("threads")),
                fnum(row.get("ratio"), 3),
                fnum(row.get("bits_per_instruction"), 3),
                fnum(row.get("compress_mib_s"), 1),
                fnum(row.get("decompress_file_mib_s"), 1),
                fnum(row.get("decompress_stream_mib_s"), 1),
                fnum(rss_mib, 1),
                "ok" if row.get("roundtrip_sha256_ok") else "FAIL",
                esc(row.get("error")) if row.get("error") else "-",
            )
        )
    lines.append("")
    lines.append(
        "Ratio is input/compressed; bits/instruction is compressed bits per "
        "64-byte record; throughput uses input (uncompressed) MiB."
    )
    lines.append("")
    return "\n".join(lines) + "\n"


def render_knockout_markdown(payload):
    lines = []
    lines.append("# Field-Knockout profile")
    lines.append("")
    for trace_block in payload.get("traces", []):
        base = trace_block["baseline"]
        lines.append(f"## {trace_block['trace']}")
        lines.append("")
        lines.append(
            f"- input: {base['input_bytes']} bytes, {base['n_instructions']} instructions"
        )
        lines.append(
            f"- baseline compressed: {base['compressed_bytes']} bytes, "
            f"{fnum(base['bits_per_instruction'], 3)} bits/instr, "
            f"ratio {fnum(base['ratio'], 3)}"
        )
        lines.append("")
        lines.append(
            "| Field | Record bytes | Compressed bytes | "
            "Savings ceiling (b/inst) | Savings % of compressed |"
        )
        lines.append("|" + "---|" * 5)
        lines.append(f"| original | - | {base['compressed_bytes']} | 0.000 | 0.00 |")
        for row in trace_block["fields"]:
            lines.append(
                "| {} | {} | {} | {} | {} |".format(
                    esc(row["field"]),
                    row["record_bytes"],
                    row["compressed_bytes"],
                    fnum(row["savings_bits_per_instruction"], 3),
                    fnum(row["savings_pct_of_compressed"], 2),
                )
            )
        lines.append("")
    lines.append(
        "Savings ceiling is the reduction in compressed size when the field is "
        "zeroed; it bounds the benefit of an ideal field-aware encoding."
    )
    lines.append("")
    return "\n".join(lines) + "\n"


# ---------------------------------------------------------------------------
# Subcommands
# ---------------------------------------------------------------------------


def cmd_run(args):
    if args.runs < 1:
        fail("--runs must be >= 1")
    if args.warmup < 0:
        fail("--warmup must be >= 0")
    if args.size_mb <= 0:
        fail("--size-mb must be > 0")
    if args.skip_mb < 0:
        fail("--skip-mb must be >= 0")

    thread_nums = parse_threads(args.threads)
    if any(t < 1 for t in thread_nums):
        fail("--threads values must be >= 1")

    chunk_sizes = parse_chunk_sizes(args.chunk_sizes)
    baselines = parse_baselines(args.baselines)

    os.makedirs(args.output_dir, exist_ok=True)
    scratch = ensure_scratch(args.scratch_dir)
    tag = args.tag or datetime.datetime.now().strftime("%Y%m%d-%H%M%S")
    timeout = args.timeout if args.timeout > 0 else None

    meta = gather_meta(args.tracezl)
    traces = discover_traces(args.traces)
    if not traces:
        fail("no traces found: " + " ".join(args.traces))

    pin_usable, pin_reason = _pin_is_usable(args)
    if not pin_usable and pin_reason not in (None, "disabled"):
        print(f"[warn] pinning disabled: {pin_reason}", file=sys.stderr)

    cfg = {
        "runs": args.runs,
        "warmup": args.warmup,
        "size_mb": args.size_mb,
        "skip_mb": args.skip_mb,
        "cpu": args.cpu if pin_usable else None,
        "chunk_sizes": chunk_sizes,
        "threads": thread_nums,
        "baselines": baselines,
        "traces": [os.path.basename(t) for t in traces],
    }

    print_meta(meta)
    compress_extra = split_extra(args.tracezl_compress_extra)
    decompress_extra = split_extra(args.tracezl_decompress_extra)

    json_path = os.path.join(args.output_dir, f"{tag}_results.json")
    csv_path = os.path.join(args.output_dir, f"{tag}_results.csv")
    md_path = os.path.join(args.output_dir, f"{tag}_results.md")

    rows = []

    def flush(write_md=False):
        payload = {"meta": meta, "config": cfg, "results": rows}
        write_json(json_path, payload)
        write_run_csv(csv_path, rows)
        if write_md:
            markdown = render_run_markdown(meta, cfg, rows)
            with open(md_path, "w") as stream:
                stream.write(markdown)
            return markdown
        return None

    for trace in traces:
        trace_name = os.path.basename(trace)
        trace_dir = tempfile.mkdtemp(
            prefix=safe_name(trace_name) + "_", dir=scratch
        )
        _register_cleanup(trace_dir)
        try:
            subset = os.path.join(
                trace_dir,
                f"subset__skip{args.skip_mb}__size{args.size_mb}.trace",
            )
            print(f"[extract] {trace_name} -> {subset}", file=sys.stderr)
            try:
                actual = extract_subset(trace, args.size_mb, args.skip_mb, subset)
            except Exception as exc:
                print(f"[error] extraction failed for {trace_name}: {exc}", file=sys.stderr)
                continue
            if actual == 0:
                print(f"[warn] empty subset for {trace_name}", file=sys.stderr)
                continue
            actual = _truncate_to_aligned(subset, actual)
            input_bytes = actual
            input_sha = sha256_file(subset)

            for chunk in chunk_sizes:
                for threads in thread_nums:
                    pin_cpu = args.cpu if (pin_usable and threads == 1) else None
                    builders = make_tracezl_builders(
                        args.tracezl,
                        chunk,
                        threads,
                        compress_extra,
                        decompress_extra,
                        config_file=args.config,
                    )
                    prefix = safe_name(
                        f"{trace_name}_tracezl_{chunk}_{threads}"
                    )
                    print(
                        f"[bench] {trace_name} tracezl chunk={chunk} threads={threads}",
                        file=sys.stderr,
                    )
                    try:
                        row = bench_config(
                            name="tracezl",
                            chunk_size=chunk,
                            threads=threads,
                            builders=builders,
                            subset_path=subset,
                            input_bytes=input_bytes,
                            input_sha=input_sha,
                            pin_cpu=pin_cpu,
                            runs=args.runs,
                            warmup=args.warmup,
                            scratch=scratch,
                            prefix=prefix,
                            timeout=timeout,
                            trace_name=trace_name,
                        )
                    except Exception as exc:
                        print(
                            f"[error] tracezl chunk={chunk} threads={threads} "
                            f"on {trace_name}: {exc}",
                            file=sys.stderr,
                        )
                        rows.append(
                            {
                                "trace": trace_name,
                                "tool": "tracezl",
                                "chunk_size": chunk,
                                "threads": threads,
                                "error": str(exc),
                            }
                        )
                    else:
                        rows.append(row)
                    flush()

            for bname in baselines:
                if bname not in SUPPORTED_BASELINES:
                    print(
                        f"[warn] unsupported baseline {bname}, skipping",
                        file=sys.stderr,
                    )
                    continue
                if shutil.which(bname) is None:
                    print(
                        f"[warn] baseline binary {bname} not found, skipping",
                        file=sys.stderr,
                    )
                    continue
                builders = make_baseline_builders(
                    bname, baseline_level(bname, args)
                )
                pin_cpu = args.cpu if pin_usable else None
                prefix = safe_name(f"{trace_name}_{bname}_1")
                print(f"[bench] {trace_name} {bname}", file=sys.stderr)
                try:
                    row = bench_config(
                        name=bname,
                        chunk_size=None,
                        threads=1,
                        builders=builders,
                        subset_path=subset,
                        input_bytes=input_bytes,
                        input_sha=input_sha,
                        pin_cpu=pin_cpu,
                        runs=args.runs,
                        warmup=args.warmup,
                        scratch=scratch,
                        prefix=prefix,
                        timeout=timeout,
                        trace_name=trace_name,
                    )
                except Exception as exc:
                    print(
                        f"[error] {bname} on {trace_name}: {exc}", file=sys.stderr
                    )
                    rows.append(
                        {
                            "trace": trace_name,
                            "tool": bname,
                            "chunk_size": None,
                            "threads": 1,
                            "error": str(exc),
                        }
                    )
                else:
                    rows.append(row)
                flush()
        finally:
            _unregister_cleanup(trace_dir)
            shutil.rmtree(trace_dir, ignore_errors=True)

    markdown = flush(write_md=True)
    print(markdown)
    print(
        f"\nWrote: {json_path}\n       {csv_path}\n       {md_path}",
        file=sys.stderr,
    )
    if any(row.get("error") for row in rows):
        return 1
    return 0


def _mutate_stream(src_path, dst_path, offset, length, chunk_bytes=4 * MIB):
    """Copy ``src_path`` to ``dst_path`` zeroing one field per record."""
    zeros = bytes(length)
    with open(src_path, "rb") as src, open(dst_path, "wb") as dst:
        carry = b""
        while True:
            data = src.read(chunk_bytes)
            if not data:
                if carry:
                    dst.write(carry)
                break
            buf = bytearray(carry + data)
            full_records = len(buf) // RECORD_BYTES
            for i in range(full_records):
                base = i * RECORD_BYTES + offset
                buf[base : base + length] = zeros
            processed = full_records * RECORD_BYTES
            dst.write(buf[:processed])
            carry = bytes(buf[processed:])


def _write_knockout_outputs(output_dir, tag, meta, cfg, traces):
    payload = {"meta": meta, "config": cfg, "traces": traces}
    json_path = os.path.join(output_dir, f"{tag}_knockout.json")
    csv_path = os.path.join(output_dir, f"{tag}_knockout.csv")
    md_path = os.path.join(output_dir, f"{tag}_knockout.md")
    write_json(json_path, payload)
    write_knockout_csv(csv_path, payload)
    markdown = render_knockout_markdown(payload)
    with open(md_path, "w") as stream:
        stream.write(markdown)
    return json_path, csv_path, md_path, markdown


def cmd_knockout(args):
    if args.size_mb <= 0:
        fail("--size-mb must be > 0")
    if args.skip_mb < 0:
        fail("--skip-mb must be >= 0")
    if args.threads < 1:
        fail("--threads must be >= 1")

    os.makedirs(args.output_dir, exist_ok=True)
    scratch = ensure_scratch(args.scratch_dir)
    tag = args.tag or datetime.datetime.now().strftime("%Y%m%d-%H%M%S")
    timeout = args.timeout if args.timeout > 0 else None

    meta = gather_meta(args.tracezl)
    traces = discover_traces(args.traces)
    if not traces:
        fail("no traces found: " + " ".join(args.traces))

    pin_usable, pin_reason = _pin_is_usable(args)
    if not pin_usable and pin_reason not in (None, "disabled"):
        print(f"[warn] pinning disabled: {pin_reason}", file=sys.stderr)
    pin_cpu = args.cpu if (pin_usable and args.threads == 1) else None

    print_meta(meta)

    builders = make_tracezl_builders(
        args.tracezl,
        args.chunk_size,
        args.threads,
        split_extra(args.tracezl_compress_extra),
        [],
        config_file=args.config,
    )

    cfg = {
        "size_mb": args.size_mb,
        "skip_mb": args.skip_mb,
        "chunk_size": args.chunk_size,
        "threads": args.threads,
        "cpu": args.cpu if pin_usable else None,
    }

    trace_results = []

    for trace in traces:
        trace_name = os.path.basename(trace)
        run_dir = tempfile.mkdtemp(
            prefix=safe_name(trace_name) + "_ko_", dir=scratch
        )
        _register_cleanup(run_dir)
        try:
            subset = os.path.join(run_dir, "subset.trace")
            print(f"[extract] {trace_name} -> {subset}", file=sys.stderr)
            try:
                actual = extract_subset(trace, args.size_mb, args.skip_mb, subset)
            except Exception as exc:
                print(
                    f"[error] extraction failed for {trace_name}: {exc}",
                    file=sys.stderr,
                )
                continue
            if actual == 0:
                print(f"[warn] empty subset for {trace_name}", file=sys.stderr)
                continue
            actual = _truncate_to_aligned(subset, actual)
            input_bytes = actual
            n_instr = input_bytes // RECORD_BYTES

            err_path = os.path.join(run_dir, "stderr.log")

            def compress_size_of(trace_path, prefix):
                comp_path = os.path.join(run_dir, prefix + ".comp")
                try:
                    cmd, redir = builders["compress"](trace_path, comp_path)
                    res = run_process(
                        maybe_pin(cmd, pin_cpu),
                        stdout_path=redir,
                        stderr_path=err_path,
                        timeout=timeout,
                    )
                    require_ok(res, "compress", "knockout:" + prefix, err_path)
                    if not os.path.exists(comp_path):
                        raise RuntimeError(
                            f"compress exited 0 but produced no output for {prefix}"
                        )
                    return os.path.getsize(comp_path)
                finally:
                    _remove_path(comp_path)
                    _remove_path(comp_path + ".config")

            print(f"[knockout] {trace_name} baseline", file=sys.stderr)
            baseline_comp = compress_size_of(subset, "base")
            baseline_bpi = (
                (baseline_comp * 8.0 / n_instr) if n_instr else None
            )

            field_rows = []
            for field_name, offset, length in CHAMPSIM_FIELDS:
                print(
                    f"[knockout] {trace_name} zero {field_name}",
                    file=sys.stderr,
                )
                mutated_path = os.path.join(run_dir, f"mut_{field_name}.trace")
                _mutate_stream(subset, mutated_path, offset, length)
                try:
                    mutated_comp = compress_size_of(
                        mutated_path, f"mut_{field_name}"
                    )
                finally:
                    _remove_path(mutated_path)

                mutated_bpi = (
                    (mutated_comp * 8.0 / n_instr) if n_instr else None
                )
                savings_bpi = (
                    (baseline_bpi - mutated_bpi)
                    if (baseline_bpi is not None and mutated_bpi is not None)
                    else None
                )
                savings_pct = (
                    ((baseline_comp - mutated_comp) / baseline_comp * 100.0)
                    if baseline_comp
                    else None
                )
                field_rows.append(
                    {
                        "field": field_name,
                        "offset": offset,
                        "record_bytes": length,
                        "compressed_bytes": mutated_comp,
                        "compression_delta": baseline_comp - mutated_comp,
                        "savings_bits_per_instruction": savings_bpi,
                        "savings_pct_of_compressed": savings_pct,
                    }
                )

            field_rows.sort(
                key=lambda r: r["savings_bits_per_instruction"] or 0.0,
                reverse=True,
            )
            trace_results.append(
                {
                    "trace": trace_name,
                    "baseline": {
                        "input_bytes": input_bytes,
                        "n_instructions": n_instr,
                        "compressed_bytes": baseline_comp,
                        "bits_per_instruction": baseline_bpi,
                        "ratio": (input_bytes / baseline_comp)
                        if baseline_comp
                        else None,
                    },
                    "fields": field_rows,
                }
            )
            _write_knockout_outputs(
                args.output_dir, tag, meta, cfg, trace_results
            )
        finally:
            _unregister_cleanup(run_dir)
            shutil.rmtree(run_dir, ignore_errors=True)

    json_path, csv_path, md_path, markdown = _write_knockout_outputs(
        args.output_dir, tag, meta, cfg, trace_results
    )
    print(markdown)
    print(
        f"\nWrote: {json_path}\n       {csv_path}\n       {md_path}",
        file=sys.stderr,
    )
    return 0


def cmd_diff(args):
    try:
        with open(args.a) as stream:
            payload_a = json.load(stream)
        with open(args.b) as stream:
            payload_b = json.load(stream)
    except (OSError, json.JSONDecodeError) as exc:
        fail(f"cannot read input JSON: {exc}")

    def key_of(row):
        return (
            row.get("trace"),
            row.get("tool"),
            row.get("chunk_size"),
            row.get("threads"),
        )

    def index(rows):
        buckets = {}
        for row in rows:
            buckets.setdefault(key_of(row), []).append(row)
        return buckets

    buckets_a = index(payload_a.get("results", []))
    buckets_b = index(payload_b.get("results", []))
    dup_a = sum(1 for v in buckets_a.values() if len(v) > 1)
    dup_b = sum(1 for v in buckets_b.values() if len(v) > 1)
    if dup_a or dup_b:
        print(
            f"[warn] duplicate result keys found (A={dup_a}, B={dup_b}); using first entries",
            file=sys.stderr,
        )
    map_a = {k: v[0] for k, v in buckets_a.items()}
    map_b = {k: v[0] for k, v in buckets_b.items()}
    keys = sorted(
        set(map_a) | set(map_b),
        key=lambda k: tuple("" if v is None else str(v) for v in k),
    )

    lines = []
    lines.append("# tracezl benchmark diff")
    lines.append("")
    lines.append(f"- A: `{args.a}`")
    lines.append(f"- B: `{args.b}`")
    lines.append("")
    lines.append(
        "| Trace | Tool | Chunk | T | Ratio | Comp MiB/s | "
        "Dec file MiB/s | Dec stream MiB/s | RSS KiB | Flags |"
    )
    lines.append("|" + "---|" * 10)

    flagged = 0
    for key in keys:
        a = map_a.get(key, {})
        b = map_b.get(key, {})
        trace, tool, chunk, threads = key

        row_flags = []
        if key not in b:
            row_flags.append("missing in B")
        if key not in a:
            row_flags.append("missing in A")

        if tool == "tracezl" and threads == 1:
            for field, label in (
                ("decompress_file_mib_s", "file"),
                ("decompress_stream_mib_s", "stream"),
            ):
                value = b.get(field)
                if value is None:
                    continue
                if value < args.threshold:
                    row_flags.append(
                        f"{STREAM_TRIGGER} {label} {value:.1f} < "
                        f"{args.threshold:g} MiB/s"
                    )

        for field, label in (
            ("compress_mib_s", "comp"),
            ("decompress_file_mib_s", "dec"),
            ("decompress_stream_mib_s", "decS"),
        ):
            va = a.get(field)
            vb = b.get(field)
            if va is None or vb is None:
                continue
            if va > 0:
                delta = (vb - va) / va * 100.0
                if delta <= -10.0:
                    row_flags.append(f"{label} {delta:+.1f}%")
            elif va == 0 and vb > 0:
                row_flags.append(f"{label} 0.0 -> {vb:.1f}")

        if row_flags:
            flagged += 1

        lines.append(
            "| {} | {} | {} | {} | {} | {} | {} | {} | {} | {} |".format(
                esc(trace),
                esc(tool),
                esc(chunk),
                esc(threads),
                fmt_transition(a.get("ratio"), b.get("ratio")),
                fmt_transition(a.get("compress_mib_s"), b.get("compress_mib_s")),
                fmt_transition(
                    a.get("decompress_file_mib_s"),
                    b.get("decompress_file_mib_s"),
                ),
                fmt_transition(
                    a.get("decompress_stream_mib_s"),
                    b.get("decompress_stream_mib_s"),
                ),
                fmt_transition(a.get("peak_rss_kb"), b.get("peak_rss_kb"), 0),
                esc("; ".join(row_flags)) if row_flags else "OK",
            )
        )

    lines.append("")
    lines.append(f"Flagged rows: {flagged}")
    lines.append("")
    markdown = "\n".join(lines) + "\n"

    print(markdown)
    if args.out:
        with open(args.out, "w") as stream:
            stream.write(markdown)
        print(f"Wrote: {args.out}", file=sys.stderr)
    return 1 if flagged else 0


# ---------------------------------------------------------------------------
# CLI
# ---------------------------------------------------------------------------


def build_parser():
    parser = argparse.ArgumentParser(
        prog="run_bench.py", description="tracezl benchmark harness"
    )
    sub = parser.add_subparsers(dest="command", required=True)

    common = argparse.ArgumentParser(add_help=False)
    common.add_argument(
        "traces",
        nargs="+",
        help="ChampSim trace files (.trace or .xz) or directories",
    )
    common.add_argument("--size-mb", type=int, default=32)
    common.add_argument("--skip-mb", type=int, default=0)
    common.add_argument("--cpu", type=int, default=0)
    common.add_argument("--no-pin", action="store_true")
    common.add_argument("--scratch-dir", default="/dev/shm/tracezl-bench")
    common.add_argument("--tracezl", default="tracezl")
    common.add_argument("--config", default=None, help="path to trained tracezl config file")
    common.add_argument("--output-dir", default=".")
    common.add_argument("--tag", default=None)
    common.add_argument(
        "--timeout",
        type=float,
        default=0.0,
        help="per-command timeout in seconds; 0 disables",
    )

    run_parser = sub.add_parser("run", parents=[common], help="run benchmarks")
    run_parser.add_argument("--runs", type=int, default=3)
    run_parser.add_argument("--warmup", type=int, default=1)
    run_parser.add_argument("--chunk-sizes", default="1M")
    run_parser.add_argument("--threads", default="1")
    run_parser.add_argument("--baselines", default="xz,zstd,lz4,gzip")
    run_parser.add_argument("--xz-level", type=int, default=6)
    run_parser.add_argument("--zstd-level", type=int, default=3)
    run_parser.add_argument("--lz4-level", type=int, default=1)
    run_parser.add_argument("--gzip-level", type=int, default=6)
    run_parser.add_argument("--tracezl-compress-extra", default="")
    run_parser.add_argument("--tracezl-decompress-extra", default="")
    run_parser.set_defaults(func=cmd_run)

    knockout_parser = sub.add_parser(
        "knockout", parents=[common], help="field-knockout profiler"
    )
    knockout_parser.add_argument("--chunk-size", default="1M")
    knockout_parser.add_argument("--threads", type=int, default=1)
    knockout_parser.add_argument("--tracezl-compress-extra", default="")
    knockout_parser.set_defaults(func=cmd_knockout)

    diff_parser = sub.add_parser("diff", help="compare two JSON result files")
    diff_parser.add_argument("a")
    diff_parser.add_argument("b")
    diff_parser.add_argument("--threshold", type=float, default=500.0)
    diff_parser.add_argument("--out", default=None)
    diff_parser.set_defaults(func=cmd_diff)

    return parser


def main(argv=None):
    _install_cleanup_handlers()
    parser = build_parser()
    args = parser.parse_args(argv)
    try:
        return args.func(args)
    finally:
        _cleanup_all()


if __name__ == "__main__":
    sys.exit(main())


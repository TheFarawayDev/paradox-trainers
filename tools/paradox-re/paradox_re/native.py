"""Loader for the optional native accelerator native/pre_native.dll.

The DLL holds the speed-critical loops (value scanning, pointer-map building, pattern search). Every
feature has a pure-Python fallback, so the tool works without it, only slower.

    from paradox_re import native
    if native.available(): ...
    fn = native.bind("pre_scan_first", ctypes.c_int64, [...])   # None if missing / no DLL
    rc = fn(...)
    if rc == native.E_NOTIMPL: ...use the Python fallback...

Each feature module binds its own exports with bind() (so they can change their own signatures
without editing this file). This module only binds the core functions of pre_native.c.

The DLL is loaded from a per-process shadow copy under .work/native/load/, never from
native/pre_native.dll itself, so native/build.bat can rebuild it while tests are running.

Environment:
    PARADOX_RE_NO_NATIVE=1   never load the DLL (forces the Python fallbacks; used by tests)
    PARADOX_RE_NATIVE_DLL    load this DLL path instead of native/pre_native.dll
"""
from __future__ import annotations

import ctypes
import glob
import os
import shutil

from .util import NATIVE_DIR, WORK_DIR

ABI_VERSION = 1
NO_NATIVE_ENV = "PARADOX_RE_NO_NATIVE"
DLL_ENV = "PARADOX_RE_NATIVE_DLL"
DLL_PATH = os.path.join(NATIVE_DIR, "pre_native.dll")

# Status codes (pre_native.h)
OK = 0
E_NOTIMPL = -1
E_ARG = -2
E_SPACE = -3

_lib = None
_loaded = False
_error = ""
_dll_used = ""


def _shadow_copy(src: str) -> str:
    d = os.path.join(WORK_DIR, "native", "load")
    os.makedirs(d, exist_ok=True)
    # Remove stale copies of processes that have exited (files still loaded cannot be deleted).
    for old in glob.glob(os.path.join(d, "pre_native-*.dll")):
        try:
            os.remove(old)
        except OSError:
            pass
    dst = os.path.join(d, "pre_native-%d.dll" % os.getpid())
    shutil.copyfile(src, dst)
    return dst


def load():
    """The loaded ctypes.CDLL, or None when the DLL is unavailable/disabled (see error())."""
    global _lib, _loaded, _error, _dll_used
    if _loaded:
        return _lib
    _loaded = True
    if os.environ.get(NO_NATIVE_ENV, "").strip() not in ("", "0"):
        _error = "disabled by %s" % NO_NATIVE_ENV
        return None
    src = os.environ.get(DLL_ENV) or DLL_PATH
    if not os.path.isfile(src):
        _error = "%s not built (run native\\build.bat)" % src
        return None
    try:
        path = _shadow_copy(src)
    except OSError:
        path = src
    try:
        lib = ctypes.CDLL(path)
        lib.pre_abi_version.restype = ctypes.c_int64
        lib.pre_abi_version.argtypes = []
        ver = lib.pre_abi_version()
    except (OSError, AttributeError) as e:
        _error = "cannot load %s: %s" % (src, e)
        return None
    if ver != ABI_VERSION:
        _error = "%s has ABI %d, expected %d (rebuild with native\\build.bat)" % (src, ver, ABI_VERSION)
        return None
    _lib, _dll_used = lib, src
    _bind_core(lib)
    return _lib


def available() -> bool:
    return load() is not None


def error() -> str:
    """Why the DLL is not available ('' when it is)."""
    load()
    return _error


def bind(name: str, restype, argtypes):
    """Return the export 'name' with its prototype set, or None if the DLL or the export is missing."""
    lib = load()
    if lib is None:
        return None
    try:
        fn = getattr(lib, name)
    except AttributeError:
        return None
    fn.restype = restype
    fn.argtypes = list(argtypes)
    return fn


def info() -> str:
    """One-line status for 'paradox-re doctor' style output."""
    lib = load()
    if lib is None:
        return "native accelerator: not loaded (%s)" % _error
    buf = ctypes.create_string_buffer(256)
    lib.pre_build_info(buf, len(buf))
    return "native accelerator: %s (%s)" % (buf.value.decode("ascii", "replace"), _dll_used)


# ------------------------------------------------------------------ core exports
_find_pattern = None


def _bind_core(lib) -> None:
    global _find_pattern
    lib.pre_build_info.restype = ctypes.c_int64
    lib.pre_build_info.argtypes = [ctypes.c_char_p, ctypes.c_size_t]
    fp = lib.pre_find_pattern
    fp.restype = ctypes.c_int64
    fp.argtypes = [ctypes.c_void_p, ctypes.c_size_t, ctypes.c_char_p, ctypes.c_char_p, ctypes.c_size_t,
                   ctypes.POINTER(ctypes.c_uint64), ctypes.c_size_t]
    _find_pattern = fp


def buffer_address(data) -> tuple[int, int]:
    """(address, length) of a bytes object or ctypes buffer without copying.
    Keep 'data' alive while the address is in use."""
    if isinstance(data, bytes):
        return ctypes.cast(ctypes.c_char_p(data), ctypes.c_void_p).value or 0, len(data)
    if isinstance(data, (bytearray, memoryview)):
        raise TypeError("pass bytes or a ctypes buffer (bytearray/memoryview need a copy)")
    return ctypes.addressof(data), ctypes.sizeof(data)


def find_pattern(data, pat: bytes, mask: bytes, start: int = 0, end: int | None = None,
                 limit: int | None = None) -> list[int] | None:
    """Native masked pattern search in data[start:end] (bytes or ctypes buffer): offsets into data
    of every (overlapping) match lying wholly inside the range, at most 'limit' of them. Returns None
    when the DLL is unavailable (the caller falls back to Python)."""
    if load() is None or _find_pattern is None:
        return None
    addr, size = buffer_address(data)
    end = size if end is None else min(end, size)
    hits: list[int] = []
    chunk = 4096 if limit is None else max(1, min(limit, 4096))
    out = (ctypes.c_uint64 * chunk)()
    pos = start
    while pos < end and (limit is None or len(hits) < limit):
        want = chunk if limit is None else min(chunk, limit - len(hits))
        n = _find_pattern(ctypes.c_void_p(addr + pos), end - pos, pat, mask, len(pat), out, want)
        if n < 0:
            return None
        hits.extend(pos + out[i] for i in range(n))
        if n < want:
            break
        pos = hits[-1] + 1
    return hits

"""Thin ctypes bindings for the Win32 APIs Paradox RE uses.

Only declarations live here (constants, structures and prototypes with argtypes/restype set) so every
module calls the API the same way and 64-bit pointers are never truncated. Higher-level logic belongs
in process.py and the feature modules.

Feature modules that need further Win32 functions (for example the debug API pieces that only
access.py uses) declare them locally in their own module rather than editing this file; see
CONTRACTS.md.
"""
from __future__ import annotations

import ctypes
import ctypes.wintypes as wt
import sys

if sys.platform != "win32":  # pragma: no cover - the tool is Windows-only by design
    raise ImportError("paradox_re requires Windows (x64)")

kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)

# ------------------------------------------------------------------ constants
PROCESS_TERMINATE = 0x0001
PROCESS_VM_OPERATION = 0x0008
PROCESS_VM_READ = 0x0010
PROCESS_VM_WRITE = 0x0020
PROCESS_DUP_HANDLE = 0x0040
PROCESS_SUSPEND_RESUME = 0x0800
PROCESS_QUERY_INFORMATION = 0x0400
PROCESS_QUERY_LIMITED_INFORMATION = 0x1000
SYNCHRONIZE = 0x00100000

THREAD_SUSPEND_RESUME = 0x0002
THREAD_GET_CONTEXT = 0x0008
THREAD_SET_CONTEXT = 0x0010
THREAD_QUERY_INFORMATION = 0x0040
THREAD_QUERY_LIMITED_INFORMATION = 0x0800

MEM_COMMIT = 0x1000
MEM_RESERVE = 0x2000
MEM_FREE = 0x10000
MEM_PRIVATE = 0x20000
MEM_MAPPED = 0x40000
MEM_IMAGE = 0x1000000

PAGE_NOACCESS = 0x01
PAGE_READONLY = 0x02
PAGE_READWRITE = 0x04
PAGE_WRITECOPY = 0x08
PAGE_EXECUTE = 0x10
PAGE_EXECUTE_READ = 0x20
PAGE_EXECUTE_READWRITE = 0x40
PAGE_EXECUTE_WRITECOPY = 0x80
PAGE_GUARD = 0x100
PAGE_NOCACHE = 0x200
PAGE_WRITECOMBINE = 0x400

PAGE_READABLE = (PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READ
                 | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)
PAGE_WRITABLE = PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY
PAGE_EXECUTABLE = PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY

LIST_MODULES_ALL = 0x03
TH32CS_SNAPPROCESS = 0x00000002
TH32CS_SNAPTHREAD = 0x00000004

ERROR_PARTIAL_COPY = 299
ERROR_ACCESS_DENIED = 5
ERROR_INVALID_PARAMETER = 87
ERROR_NO_MORE_FILES = 18

STILL_ACTIVE = 259
INVALID_HANDLE_VALUE = ctypes.c_void_p(-1).value
MAX_PATH = 260
USER_SPACE_END = 0x7FFF_FFFF_0000  # highest user-mode address on x64 Windows (approx.)


# ------------------------------------------------------------------ structures
class MEMORY_BASIC_INFORMATION(ctypes.Structure):
    """MEMORY_BASIC_INFORMATION64 (the native layout on x64)."""
    _fields_ = [
        ("BaseAddress", ctypes.c_uint64),
        ("AllocationBase", ctypes.c_uint64),
        ("AllocationProtect", wt.DWORD),
        ("PartitionId", wt.WORD),
        ("RegionSize", ctypes.c_uint64),
        ("State", wt.DWORD),
        ("Protect", wt.DWORD),
        ("Type", wt.DWORD),
    ]


class MODULEINFO(ctypes.Structure):
    _fields_ = [
        ("lpBaseOfDll", ctypes.c_void_p),
        ("SizeOfImage", wt.DWORD),
        ("EntryPoint", ctypes.c_void_p),
    ]


class PROCESSENTRY32W(ctypes.Structure):
    _fields_ = [
        ("dwSize", wt.DWORD),
        ("cntUsage", wt.DWORD),
        ("th32ProcessID", wt.DWORD),
        ("th32DefaultHeapID", ctypes.c_void_p),
        ("th32ModuleID", wt.DWORD),
        ("cntThreads", wt.DWORD),
        ("th32ParentProcessID", wt.DWORD),
        ("pcPriClassBase", ctypes.c_long),
        ("dwFlags", wt.DWORD),
        ("szExeFile", ctypes.c_wchar * MAX_PATH),
    ]


class THREADENTRY32(ctypes.Structure):
    _fields_ = [
        ("dwSize", wt.DWORD),
        ("cntUsage", wt.DWORD),
        ("th32ThreadID", wt.DWORD),
        ("th32OwnerProcessID", wt.DWORD),
        ("tpBasePri", ctypes.c_long),
        ("tpDeltaPri", ctypes.c_long),
        ("dwFlags", wt.DWORD),
    ]


class SYSTEM_INFO(ctypes.Structure):
    _fields_ = [
        ("wProcessorArchitecture", wt.WORD),
        ("wReserved", wt.WORD),
        ("dwPageSize", wt.DWORD),
        ("lpMinimumApplicationAddress", ctypes.c_void_p),
        ("lpMaximumApplicationAddress", ctypes.c_void_p),
        ("dwActiveProcessorMask", ctypes.c_void_p),
        ("dwNumberOfProcessors", wt.DWORD),
        ("dwProcessorType", wt.DWORD),
        ("dwAllocationGranularity", wt.DWORD),
        ("wProcessorLevel", wt.WORD),
        ("wProcessorRevision", wt.WORD),
    ]


# ------------------------------------------------------------------ prototypes
def _proto(name: str, restype, *argtypes):
    fn = getattr(kernel32, name)
    fn.restype = restype
    fn.argtypes = list(argtypes)
    return fn


SIZE_T = ctypes.c_size_t
PSIZE_T = ctypes.POINTER(ctypes.c_size_t)
LPVOID = ctypes.c_void_p

OpenProcess = _proto("OpenProcess", wt.HANDLE, wt.DWORD, wt.BOOL, wt.DWORD)
OpenThread = _proto("OpenThread", wt.HANDLE, wt.DWORD, wt.BOOL, wt.DWORD)
CloseHandle = _proto("CloseHandle", wt.BOOL, wt.HANDLE)
GetCurrentProcess = _proto("GetCurrentProcess", wt.HANDLE)
GetCurrentProcessId = _proto("GetCurrentProcessId", wt.DWORD)
GetExitCodeProcess = _proto("GetExitCodeProcess", wt.BOOL, wt.HANDLE, ctypes.POINTER(wt.DWORD))
IsWow64Process = _proto("IsWow64Process", wt.BOOL, wt.HANDLE, ctypes.POINTER(wt.BOOL))
QueryFullProcessImageNameW = _proto("QueryFullProcessImageNameW", wt.BOOL, wt.HANDLE, wt.DWORD,
                                    wt.LPWSTR, ctypes.POINTER(wt.DWORD))
VirtualQueryEx = _proto("VirtualQueryEx", SIZE_T, wt.HANDLE, LPVOID,
                        ctypes.POINTER(MEMORY_BASIC_INFORMATION), SIZE_T)
VirtualProtectEx = _proto("VirtualProtectEx", wt.BOOL, wt.HANDLE, LPVOID, SIZE_T, wt.DWORD,
                          ctypes.POINTER(wt.DWORD))
ReadProcessMemory = _proto("ReadProcessMemory", wt.BOOL, wt.HANDLE, LPVOID, LPVOID, SIZE_T, PSIZE_T)
WriteProcessMemory = _proto("WriteProcessMemory", wt.BOOL, wt.HANDLE, LPVOID, LPVOID, SIZE_T, PSIZE_T)
FlushInstructionCache = _proto("FlushInstructionCache", wt.BOOL, wt.HANDLE, LPVOID, SIZE_T)
GetSystemInfo = _proto("GetSystemInfo", None, ctypes.POINTER(SYSTEM_INFO))

K32EnumProcessModulesEx = _proto("K32EnumProcessModulesEx", wt.BOOL, wt.HANDLE,
                                 ctypes.POINTER(wt.HMODULE), wt.DWORD, ctypes.POINTER(wt.DWORD), wt.DWORD)
K32GetModuleBaseNameW = _proto("K32GetModuleBaseNameW", wt.DWORD, wt.HANDLE, wt.HMODULE, wt.LPWSTR, wt.DWORD)
K32GetModuleFileNameExW = _proto("K32GetModuleFileNameExW", wt.DWORD, wt.HANDLE, wt.HMODULE, wt.LPWSTR,
                                 wt.DWORD)
K32GetModuleInformation = _proto("K32GetModuleInformation", wt.BOOL, wt.HANDLE, wt.HMODULE,
                                 ctypes.POINTER(MODULEINFO), wt.DWORD)

CreateToolhelp32Snapshot = _proto("CreateToolhelp32Snapshot", wt.HANDLE, wt.DWORD, wt.DWORD)
Process32FirstW = _proto("Process32FirstW", wt.BOOL, wt.HANDLE, ctypes.POINTER(PROCESSENTRY32W))
Process32NextW = _proto("Process32NextW", wt.BOOL, wt.HANDLE, ctypes.POINTER(PROCESSENTRY32W))
Thread32First = _proto("Thread32First", wt.BOOL, wt.HANDLE, ctypes.POINTER(THREADENTRY32))
Thread32Next = _proto("Thread32Next", wt.BOOL, wt.HANDLE, ctypes.POINTER(THREADENTRY32))


def last_error() -> int:
    return ctypes.get_last_error()


def win_error(what: str, code: int | None = None) -> OSError:
    """OSError carrying the Win32 error code and its message text."""
    code = last_error() if code is None else code
    err = ctypes.WinError(code)
    return OSError(err.errno, "%s: %s" % (what, err.strerror), None, code)


def page_size() -> int:
    info = SYSTEM_INFO()
    GetSystemInfo(ctypes.byref(info))
    return int(info.dwPageSize)


def protection_string(protect: int) -> str:
    """Short 'rwx' style description of a PAGE_* value, e.g. 'rw-', 'r-x', 'rwxc' (c = copy-on-write),
    with '+g' for guard pages."""
    base = protect & 0xFF
    table = {
        PAGE_NOACCESS: "---", PAGE_READONLY: "r--", PAGE_READWRITE: "rw-", PAGE_WRITECOPY: "rwc",
        PAGE_EXECUTE: "--x", PAGE_EXECUTE_READ: "r-x", PAGE_EXECUTE_READWRITE: "rwx",
        PAGE_EXECUTE_WRITECOPY: "rwxc",
    }
    s = table.get(base, "?%02X" % base)
    if protect & PAGE_GUARD:
        s += "+g"
    return s


def type_string(mem_type: int) -> str:
    return {MEM_IMAGE: "image", MEM_MAPPED: "mapped", MEM_PRIVATE: "private"}.get(mem_type, "?")

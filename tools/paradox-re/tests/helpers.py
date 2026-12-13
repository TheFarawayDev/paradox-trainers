"""Shared test helpers: import path setup, safety deny list, and the test target controller.

Every test module imports this first:

    import helpers                      # puts tools/paradox-re on sys.path, sets the deny list
    from paradox_re.process import Process

    with helpers.TargetProcess() as t:  # builds tests/target if needed, launches it, waits for 'ready'
        addr = t.address("treasury")    # ground truth from the target's JSON file
        t.set("treasury", 500.25)       # commands go through the target's stdin
        t.tick()
        t.get("treasury")               # -> 525.25
    # leaving the block sends 'quit' and, if needed, terminates the target by its own handle/PID

Only processes started here are ever controlled or terminated.
"""
from __future__ import annotations

import atexit
import json
import os
import queue
import shutil
import subprocess
import sys
import threading
import time
import uuid

TESTS_DIR = os.path.dirname(os.path.abspath(__file__))
TOOL_ROOT = os.path.dirname(TESTS_DIR)
if TOOL_ROOT not in sys.path:
    sys.path.insert(0, TOOL_ROOT)

# Safety net: Paradox RE refuses to open these process names (see process.check_allowed). Tests must
# never touch a real game, even by accident (e.g. a name-based open picking the wrong process).
_DENY = ["SupremeRuler2030.exe"]
_cur = [n for n in os.environ.get("PARADOX_RE_DENY", "").replace(",", ";").split(";") if n.strip()]
os.environ["PARADOX_RE_DENY"] = ";".join(_cur + [n for n in _DENY if n.lower() not in
                                                 {c.strip().lower() for c in _cur}])

TARGET_DIR = os.path.join(TESTS_DIR, "target")
TARGET_SRC = os.path.join(TARGET_DIR, "target.cpp")
TARGET_BUILD = os.path.join(TARGET_DIR, "build.bat")
TARGET_EXE = os.path.join(TARGET_DIR, "target.exe")
TARGET_V2_EXE = os.path.join(TARGET_DIR, "target_v2.exe")
NATIVE_DIR = os.path.join(TOOL_ROOT, "native")
NATIVE_DLL = os.path.join(NATIVE_DIR, "pre_native.dll")
WORK_DIR = os.path.join(TOOL_ROOT, ".work")
GAME_EXE = r"C:/Program Files (x86)/Steam/steamapps/common/Supreme Ruler 2030/SupremeRuler2030.exe"

CREATE_NO_WINDOW = 0x08000000
_build_lock = threading.Lock()
_running: set = set()


# ------------------------------------------------------------------ builds
def _mtime(p: str) -> float:
    try:
        return os.path.getmtime(p)
    except OSError:
        return 0.0


def _stale(outputs, inputs) -> bool:
    newest_in = max(_mtime(p) for p in inputs)
    return any(_mtime(o) == 0.0 or _mtime(o) < newest_in for o in outputs)


def _run_bat(path: str, timeout: float = 600) -> None:
    r = subprocess.run(["cmd", "/c", path], capture_output=True, text=True, timeout=timeout,
                       creationflags=CREATE_NO_WINDOW)
    if r.returncode != 0:
        raise RuntimeError("%s failed (exit %d):\n%s%s" % (path, r.returncode, r.stdout, r.stderr))


def build_target(force: bool = False) -> None:
    """Build tests/target/target.exe and target_v2.exe if missing or older than their sources."""
    with _build_lock:
        if force or _stale([TARGET_EXE, TARGET_V2_EXE], [TARGET_SRC, TARGET_BUILD]):
            _run_bat(TARGET_BUILD)


def build_native(force: bool = False) -> None:
    """Build native/pre_native.dll if missing or older than any native source."""
    srcs = [os.path.join(NATIVE_DIR, n) for n in os.listdir(NATIVE_DIR)
            if n.endswith((".c", ".h", ".bat"))]
    with _build_lock:
        if force or _stale([NATIVE_DLL], srcs):
            _run_bat(os.path.join(NATIVE_DIR, "build.bat"))


# ------------------------------------------------------------------ target controller
class TargetError(RuntimeError):
    pass


class TargetProcess:
    """Launches and controls one instance of the test target.

    variant      1 = target.exe, 2 = target_v2.exe (simulated game update)
    unique_name  run a copy with a unique file name (e.g. 'pre_target_1a2b3c4d.exe') so name-based
                 opens (Process.open("<name>")) can never pick another test's instance
    exe_name     run a copy with exactly this file name (e.g. 'My-Game-Win64-Shipping.exe'), in a
                 private directory
    timeout      seconds to wait for 'ready' and for each command reply
    """

    def __init__(self, variant: int = 1, unique_name: bool = False, timeout: float = 15.0,
                 exe_name: str | None = None):
        if variant not in (1, 2):
            raise ValueError("variant must be 1 or 2")
        self.variant = variant
        self.unique_name = unique_name
        self.exe_name = exe_name
        self.timeout = timeout
        self.popen: subprocess.Popen | None = None
        self.pid = 0
        self.truth: dict = {}
        self.run_dir = ""
        self.exe_path = ""
        self.truth_path = ""
        self._lines: queue.Queue = queue.Queue()

    # -------------------------------------------------------------- lifecycle
    def start(self) -> "TargetProcess":
        build_target()
        src = TARGET_EXE if self.variant == 1 else TARGET_V2_EXE
        self.run_dir = os.path.join(WORK_DIR, "target", "run-" + uuid.uuid4().hex[:12])
        os.makedirs(self.run_dir, exist_ok=True)
        if self.unique_name or self.exe_name:
            name = self.exe_name or "pre_target_%s.exe" % uuid.uuid4().hex[:8]
            self.exe_path = os.path.join(self.run_dir, name)
            shutil.copyfile(src, self.exe_path)
        else:
            self.exe_path = src
        self.truth_path = os.path.join(self.run_dir, "truth.json")
        self.popen = subprocess.Popen([self.exe_path, self.truth_path], stdin=subprocess.PIPE,
                                      stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True,
                                      bufsize=1, creationflags=CREATE_NO_WINDOW)
        _running.add(self)
        threading.Thread(target=self._reader, daemon=True).start()
        line = self._next_line()
        if not line.startswith("ready "):
            self.stop()
            raise TargetError("target did not start: %r" % line)
        self.pid = int(line.split()[1])
        if self.pid != self.popen.pid:
            self.stop()
            raise TargetError("target reported pid %d, expected %d" % (self.pid, self.popen.pid))
        self.reload_truth()
        return self

    def _reader(self) -> None:
        p = self.popen
        try:
            for line in p.stdout:
                self._lines.put(line.rstrip("\r\n"))
        except (OSError, ValueError):
            pass
        self._lines.put(None)

    def _next_line(self) -> str:
        try:
            line = self._lines.get(timeout=self.timeout)
        except queue.Empty:
            raise TargetError("target did not answer within %.0f s" % self.timeout) from None
        if line is None:
            raise TargetError("target exited (code %s)" % (self.popen.poll() if self.popen else "?"))
        return line

    @property
    def running(self) -> bool:
        return self.popen is not None and self.popen.poll() is None

    def stop(self) -> None:
        """Ask the target to quit; terminate it (our own child, by handle) if it does not."""
        p = self.popen
        if p is None:
            return
        try:
            if p.poll() is None:
                try:
                    p.stdin.write("quit\n")
                    p.stdin.flush()
                    p.wait(timeout=5)
                except (OSError, ValueError, subprocess.TimeoutExpired):
                    pass
            if p.poll() is None:
                p.kill()
                p.wait(timeout=10)
        finally:
            for s in (p.stdin, p.stdout):
                try:
                    if s:
                        s.close()
                except OSError:
                    pass
            self.popen = None
            _running.discard(self)
            if self.run_dir:
                shutil.rmtree(self.run_dir, ignore_errors=True)

    def __enter__(self) -> "TargetProcess":
        return self.start()

    def __exit__(self, *exc) -> None:
        self.stop()

    # -------------------------------------------------------------- commands
    def command(self, line: str) -> str:
        """Send one command line; return the text after 'ok' (raises TargetError on 'err')."""
        if not self.running:
            raise TargetError("target is not running")
        self.popen.stdin.write(line.strip() + "\n")
        self.popen.stdin.flush()
        reply = self._next_line()
        if reply == "ok":
            return ""
        if reply.startswith("ok "):
            return reply[3:]
        raise TargetError("%s -> %s" % (line.strip(), reply))

    def _parse(self, name: str, text: str):
        return float(text) if self.value_info(name)["type"] in ("f32", "f64") else int(text)

    def get(self, name: str):
        """Current value as the target sees it (int or float)."""
        return self._parse(name, self.command("get %s" % name))

    def set(self, name: str, value) -> object:
        return self._parse(name, self.command("set %s %r" % (name, value)))

    def add(self, name: str, delta) -> object:
        return self._parse(name, self.command("add %s %r" % (name, delta)))

    def tick(self, n: int = 1) -> int:
        """Run SimTick n times; returns the world tick counter."""
        return int(self.command("tick %d" % n))

    def auto(self, ms: int) -> None:
        """Background SimTick every 'ms' milliseconds (0 stops)."""
        self.command("auto %d" % ms)

    def realloc(self) -> dict:
        """Move the country array and inventory to new heap blocks; returns the new truth."""
        self.command("realloc")
        return self.reload_truth()

    def reload_truth(self) -> dict:
        """Ask the target to rewrite its truth file and load it."""
        if self.running and self.truth:
            self.command("dump")
        deadline = time.time() + self.timeout
        while True:
            try:
                with open(self.truth_path, "r", encoding="utf-8") as f:
                    self.truth = json.load(f)
                return self.truth
            except (OSError, ValueError):
                if time.time() > deadline:
                    raise
                time.sleep(0.05)

    # -------------------------------------------------------------- ground truth
    @property
    def module_name(self) -> str:
        return self.truth["module"]

    @property
    def module_base(self) -> int:
        return self.truth["module_base"]

    def value_names(self) -> list[str]:
        return list(self.truth["values"])

    def value_info(self, name: str) -> dict:
        """{'type', 'address', 'value', 'chain': {'module', 'base_rva', 'root', 'offsets'}} as of the
        last truth load (call reload_truth() after changing values to refresh 'value')."""
        return self.truth["values"][name]

    def address(self, name: str) -> int:
        return self.truth["values"][name]["address"]

    def value_type(self, name: str):
        from paradox_re.types import ValueType
        return ValueType.parse_name(self.truth["values"][name]["type"])

    def chain(self, name: str) -> tuple[str, int, list[int]]:
        """(module name, base RVA, CE-style offsets) of the stable pointer path to a value."""
        c = self.truth["values"][name]["chain"]
        return c["module"], c["base_rva"], list(c["offsets"])


def launch_target(**kwargs) -> TargetProcess:
    """Alias usable as 'with launch_target() as t:'."""
    return TargetProcess(**kwargs)


@atexit.register
def _cleanup() -> None:
    for t in list(_running):
        try:
            t.stop()
        except Exception:
            pass

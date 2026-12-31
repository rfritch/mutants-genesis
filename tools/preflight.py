"""Before a build: is everything there that it needs? So that nothing is found missing halfway. Also keeps a window open that would
close on an error message."""
import ctypes
import importlib.util
import os
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))


def modules():
    lacking = [pip for name, pip in (("numpy", "numpy"), ("PIL", "Pillow")) if not importlib.util.find_spec(name)]
    if lacking:
        return f"Python packages are missing: {', '.join(lacking)}. Install them with:\n    \"{sys.executable}\" -m pip install {' '.join(lacking)}"


def arcade_files():
    from xmen_rom import find_files
    try:
        find_files()
    except SystemExit as e:
        return str(e)


def m68k(tools):
    for t in tools:
        try:
            if subprocess.run([str(t), "--version"], capture_output=True).returncode == 0:
                continue
        except OSError:
            pass
        return f"The Genesis compiler does not start: {t}"


def host_compiler():
    """Also whether Python can load what it makes: a 32-bit compiler doesn't go with a 64-bit Python."""
    from convert_audio import compile_host
    with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as d:
        src, lib = Path(d) / "try.c", Path(d) / ("try.dll" if os.name == "nt" else "try.so")
        src.write_text("int answer(void) { return 42; }\n")
        try:
            compile_host("-shared", "-fPIC", "-o", lib, src)
            code = f"import ctypes, sys; sys.exit(ctypes.CDLL({str(lib)!r}).answer() != 42)"
            if subprocess.run([sys.executable, "-c", code], capture_output=True).returncode:
                return "The C compiler for this computer makes programs that this Python cannot load (32-bit and 64-bit mixed?)"
        except SystemExit as e:
            return str(e)


def check(tools):
    problems = [p for p in [modules()] if p]
    if not problems:            # the rest needs those packages
        problems = [p for p in (arcade_files(), m68k(tools), host_compiler()) if p]
    if problems:
        sys.exit("The build cannot start:\n\n" + "\n\n".join(f"{i}. {p}" for i, p in enumerate(problems, 1)))


def own_window():
    """Started with a double click: nobody else uses this console window, and it closes with the program."""
    if os.name != "nt" or not sys.stdin or not sys.stdin.isatty():
        return False
    return ctypes.windll.kernel32.GetConsoleProcessList((ctypes.c_uint32 * 8)(), 8) <= 3      # py.exe, a venv's python, python


def guarded(main):
    """Runs main(). Whatever goes wrong is shown, and stays on the screen."""
    code = 0
    try:
        main()
    except SystemExit as e:
        code = e.code if isinstance(e.code, int) else 1 if e.code else 0
        if e.code and not isinstance(e.code, int):
            print(f"\n{e.code}", file=sys.stderr)
    except KeyboardInterrupt:
        code = 1
        print("\nStopped", file=sys.stderr)
    except BaseException:
        import traceback
        code = 1
        traceback.print_exc()
    if own_window():
        try:
            input("\nPress Enter to close this window...")
        except (EOFError, KeyboardInterrupt):
            pass
    sys.exit(code)

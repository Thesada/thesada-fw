# libsodium for the native envs. Homebrew keeps it off the default compiler
# paths on macOS, so add its prefix there. Linux finds the system package.
import shutil
import subprocess
import sys

Import("env")

if sys.platform == "darwin" and shutil.which("brew"):
    r = subprocess.run(["brew", "--prefix", "libsodium"], capture_output=True, text=True)
    prefix = r.stdout.strip() if r.returncode == 0 else ""
    if prefix:
        env.Append(CPPPATH=[prefix + "/include"], LIBPATH=[prefix + "/lib"])

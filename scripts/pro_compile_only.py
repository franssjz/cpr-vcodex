"""Block device-write targets before PlatformIO initializes a Pro uploader."""
from SCons.Script import COMMAND_LINE_TARGETS

# These environments have no verified first-install route. Fail closed even
# for aliases, erase-only actions and filesystem uploads.
for target in COMMAND_LINE_TARGETS:
    if target not in {"buildprog", "size", "checkprogsize", "clean", "idedata", "envdump",
                      "compiledb", "package_vcodex", "monitor", "buildfs", "buildprj"}:
        raise RuntimeError(f"X4 Pro is compile-only. Target {target!r} is not permitted.")

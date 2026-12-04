"""PlatformIO post-build step: make the serial DFU package of an application environment carry the loader too.

`make upload` updates a board over the bootloader's serial DFU, which writes one image from the application start the
bootloader jumps to. With the loader in front of Kite that image is the loader, the state record of the application
and the application (scripts/combined_uf2.py), so the package PlatformIO generates for the application alone is
replaced by one of the combined image, for the SoftDevice of the board (`--sd-req`). An application on its own is
never uploaded: it would leave the state record naming the previous application. The loader's own image is built
first and copied out of `.pio/build` (`make upload` does both, `combined_uf2.loader_image_path()` says where to and
why); this stops the upload when it is missing.
"""

import subprocess
import sys
from pathlib import Path

Import("env")  # noqa: F821  (provided by PlatformIO's SCons)
from SCons.Script import COMMAND_LINE_TARGETS  # noqa: E402  (provided by PlatformIO's SCons)

sys.path.insert(0, str(Path(env["PROJECT_DIR"]) / "scripts"))  # noqa: F821
import combined_uf2  # noqa: E402
import layout_header  # noqa: E402


def package_combined(target, source, env):  # noqa: ARG001
    """Replace the DFU package beside the firmware with one of the combined image."""
    project = Path(env["PROJECT_DIR"])
    name = env.subst("$PIOENV")
    zip_path = Path(env.subst("$BUILD_DIR/${PROGNAME}.zip"))
    variant = env.GetProjectOption("custom_softdevice")
    loader_hex = combined_uf2.loader_image_path(project, name)
    if not loader_hex.is_file():
        print(f"pio_combined_dfu: {loader_hex} does not exist: build the loader first (`make upload` does)", file=sys.stderr)
        env.Exit(1)
    try:
        _, image, _, _ = combined_uf2.combined_image(
            layout_header.layout_of(variant), loader_hex, Path(env.subst("$BUILD_DIR/${PROGNAME}.hex")),
            combined_uf2.firmware_version(env["CPPDEFINES"]), combined_uf2.protocol_of((project / "BRIDLE_VERSION").read_text()))
    except ValueError as error:
        print(f"pio_combined_dfu: {error}", file=sys.stderr)
        env.Exit(1)
    combined = zip_path.with_name("combined.bin")
    combined.write_bytes(image)
    core = Path(env.PioPlatform().get_package_dir("tool-adafruit-nrfutil"))
    subprocess.run([env.subst("$PYTHONEXE"), str(core / "adafruit-nrfutil.py"), "dfu", "genpkg", "--dev-type", "0x0052",
                    "--sd-req", layout_header.SD_FWID[variant], "--application", str(combined), str(zip_path)],
                   check=True)
    print(f"DFU package of loader, record and application: {zip_path}")


# Only an upload needs the combined package; a plain build must not need the loader's image. The package is made
# before every upload, not after the build of the zip: a zip that a plain build left up to date is not built again, so
# an action on the zip would not run and the application alone would be sent.
if "upload" in COMMAND_LINE_TARGETS:  # noqa: F821
    env.AddPreAction("upload", package_combined)  # noqa: F821

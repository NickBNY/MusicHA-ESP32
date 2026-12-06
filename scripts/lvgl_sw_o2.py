# Compile LVGL's software draw code (lvgl/src/draw/sw) at -O2, everything else
# unchanged. The project and the framework default stays -Os (see the -Os comment
# in platformio.ini).
#
# Opt-in per environment through the project option
#     custom_lvgl_sw_o2 = 1
# Any other value, or no option, leaves the build exactly as before. The shipped
# release environments take the value from [release_opts] lvgl_sw_o2 in
# platformio.ini (0 today), so one line there switches all of them.
#
# Why a pre: script and a middleware: library builders clone the project
# environment while the build script runs, and collect their sources right then, so
# a post: script is too late. A middleware registered here is copied into the lvgl
# builder's clone and rewrites only the objects whose source path is under
# lvgl/src/draw/sw. GCC takes the last -O on the line, and the override appends -O2
# after the framework's -Os in CCFLAGS.
#
try:
    Import("env")  # type: ignore  # PlatformIO SCons function, not available in IDE
except Exception:
    env = None  # type: ignore


def _enabled(project_env):
    try:
        return str(project_env.GetProjectOption("custom_lvgl_sw_o2", "0")).strip() == "1"
    except Exception:
        return False


PATTERN = "*lvgl/src/draw/sw/*"
# OFF in every shipped environment. Plain -O2 does not link: lv_conf.h puts
# LV_ATTRIBUTE_FAST_MEM (the blend and mask inner loops) in IRAM, IRAM shares
# internal SRAM with DRAM on the P4, and plain -O2 overflows sram_low by 24,216 B.
# The flags below cap inlining and drop alignment padding so it links. Measured on
# esp32_4inch against -Os (internal SRAM 298,460 B, firmware.bin 2,763,520 B):
#   these flags          internal SRAM +32,360 B, firmware.bin +37,952 B
#   -O2 -fno-inline      internal SRAM +20,968 B, firmware.bin +24,912 B
# Internal SRAM is the DMA pool the SDIO radio needs and DMA exhaustion is the
# documented crash cause. The speed gain is unmeasured. The item was approved in
# principle assuming no memory cost; the measured cost is why it ships OFF until a
# hardware soak shows free DMA stays healthy. Enable: lvgl_sw_o2 = 1 in [release_opts].
# Turning it on needs a hardware soak that watches free DMA (DEBUG_DMA_TELEMETRY).
O2_FLAGS = ["-O2", "-fno-inline-functions", "-fno-inline-small-functions",
            "--param=max-inline-insns-single=20", "-fno-align-functions",
            "-fno-align-jumps", "-fno-align-loops", "-fno-align-labels"]


def _o2(lib_env, node):
    return lib_env.Object(node, CCFLAGS=lib_env["CCFLAGS"] + O2_FLAGS)


def apply():
    if env is None or not _enabled(env):
        print("[lvgl_sw_o2] off: LVGL draw/sw stays at the project default (-Os)")
        return
    env.AddBuildMiddleware(_o2, PATTERN)  # type: ignore
    print("[lvgl_sw_o2] on: LVGL src/draw/sw compiled with %s" % " ".join(O2_FLAGS))


apply()

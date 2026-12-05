#pragma once
/**
 * Framework-free ESP32-P4 silicon-revision logic: does this image fit this
 * chip, and which release asset belongs to it. Host-tested by test/test_chip_rev.
 *
 * Revisions are encoded as major*100 + minor (v1.3 = 103, v3.2 = 302), the same
 * encoding as efuse_hal_chip_revision() and CONFIG_ESP32P4_REV_MIN_FULL.
 *
 * ESP-IDF treats the pre-v3 family (v0.x, v1.x) and the v3 family as mutually
 * exclusive builds. Nothing in this toolchain makes the bootloader enforce the
 * image header range (the header is built open, 0..65535), so the app has to.
 */
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>

namespace chiprev {

constexpr uint16_t REV_OPEN = 0xFFFFu;   // header max_chip_rev_full when nothing was declared

inline bool isRev3Family(unsigned rev) { return rev >= 300; }

enum Fit : uint8_t {
    FIT_OK = 0,
    FIT_WARN_OUT_OF_RANGE,   // same family, outside the declared range: run, but say so
    FIT_REFUSE_FAMILY,       // pre-v3 image on v3 silicon, or the reverse: do not run
    FIT_UNKNOWN,             // the chip revision could not be read
};

// chipRev 0 means unknown and never refuses. The family rule is the only one
// that refuses: a v3.0 chip on the v3.1+ build (minFull 301) still runs today.
inline Fit fit(unsigned chipRev, bool buildIsRev3, unsigned minFull, unsigned maxFull) {
    if (chipRev == 0) return FIT_UNKNOWN;
    if (isRev3Family(chipRev) != buildIsRev3) return FIT_REFUSE_FAMILY;
    if (chipRev < minFull || chipRev > maxFull) return FIT_WARN_OUT_OF_RANGE;
    return FIT_OK;
}

inline const char* fitName(Fit f) {
    switch (f) {
        case FIT_OK:                return "ok";
        case FIT_WARN_OUT_OF_RANGE: return "outside range";
        case FIT_REFUSE_FAMILY:     return "WRONG FAMILY";
        default:                    return "unknown";
    }
}

// "v1.3"; "open" for an unset header maximum; "?" for an unknown (0) revision.
inline void formatRev(char* buf, size_t n, unsigned rev) {
    if (!buf || n == 0) return;
    if (rev == REV_OPEN) snprintf(buf, n, "open");
    else if (rev == 0)   snprintf(buf, n, "?");
    else                 snprintf(buf, n, "v%u.%u", rev / 100, rev % 100);
}

struct OtaAsset {
    const char* asset;       // "" when no published image fits this chip and screen
    bool        allowLegacy; // accept the unsuffixed firmware.bin (a pre-rev3 4" build)
};

// Silicon decides when it is known (chipRev != 0), otherwise the build family.
// The 7" has no rev3 build, so rev3 silicon on the 7" has no valid asset.
inline OtaAsset otaAsset(bool screen7, unsigned chipRev, bool buildIsRev3) {
    const bool rev3 = chipRev != 0 ? isRev3Family(chipRev) : buildIsRev3;
    if (screen7) {
        if (rev3) return { "", false };
        return { "firmware-7inch.bin", false };
    }
    if (rev3) return { "firmware-4inch-r3.bin", false };
    return { "firmware-4inch.bin", true };
}

}  // namespace chiprev

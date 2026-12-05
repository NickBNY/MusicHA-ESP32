#pragma once
/**
 * Bars shown by the player's Wi-Fi badge. Header-only, host-tested (test_wifi_badge).
 * Thresholds match the Wi-Fi screen: > -60 -> 4, > -67 -> 3, > -75 -> 2, else 1.
 */
namespace wifibadge {
// 0 = not connected, 1..4 = lit bars, -1 = connected but no RSSI sample yet.
inline int litBars(int rssi, bool connected, bool haveSample) {
    if (!connected) return 0;
    if (!haveSample) return -1;
    if (rssi > -60) return 4;
    if (rssi > -67) return 3;
    if (rssi > -75) return 2;
    return 1;
}
}  // namespace wifibadge

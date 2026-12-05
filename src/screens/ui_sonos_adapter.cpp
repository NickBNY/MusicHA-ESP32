/**
 * Adapter between the Amber player widgets and SonosController. See ui_sonos_adapter.h.
 */
#include <string.h>
#include <stdio.h>
#include <type_traits>
#include <utility>
#include "ui_common.h"
#include "ui_sonos_adapter.h"
#include "ui_volume_ring_logic.h"
namespace uiso {
namespace {
using SC = SonosController;
// ── Compile-time detection of the newer controller contract ──────────────────
template <class T, class = void> struct has_groupMembers : std::false_type {};
template <class T> struct has_groupMembers<T, std::void_t<decltype(std::declval<T&>().groupMembers((int*)nullptr, 0))>> : std::true_type {};
template <class T, class = void> struct has_groupVolume : std::false_type {};
template <class T> struct has_groupVolume<T, std::void_t<decltype(std::declval<T&>().groupVolume())>> : std::true_type {};
template <class T, class = void> struct has_setGroupVolume : std::false_type {};
template <class T> struct has_setGroupVolume<T, std::void_t<decltype(std::declval<T&>().setGroupVolume(0))>> : std::true_type {};
template <class T, class = void> struct has_deviceVolume : std::false_type {};
template <class T> struct has_deviceVolume<T, std::void_t<decltype(std::declval<T&>().deviceVolume(0))>> : std::true_type {};
template <class T, class = void> struct has_setDeviceVolume : std::false_type {};
template <class T> struct has_setDeviceVolume<T, std::void_t<decltype(std::declval<T&>().setDeviceVolume(0, 0))>> : std::true_type {};
template <class T, class = void> struct has_volumeState : std::false_type {};
template <class T> struct has_volumeState<T, std::void_t<decltype(static_cast<int>(std::declval<T&>().volumeState()))>> : std::true_type {};
template <class T, class = void> struct has_requestVolumeRefresh : std::false_type {};
template <class T> struct has_requestVolumeRefresh<T, std::void_t<decltype(std::declval<T&>().requestVolumeRefresh())>> : std::true_type {};
// ── Fallback write tracking (LVGL task only) ─────────────────────────────────
// The target of the last volume write: -2 none, -1 the group, otherwise a device index.
int               s_fb_target = -2;
vring::VolConfirm s_fb;
int indexOf(const SonosDevice* d) {
    if (!d) return -1;
    const int cnt = sonos.getDeviceCount();
    for (int i = 0; i < cnt; i++) if (sonos.getDevice(i) == d) return i;
    return -1;
}
void fbBegin(int target, int vol) {
    s_fb_target = target;
    s_fb.begin(millis(), vring::clamp100(vol));
}
}  // namespace
int selectedIndex() { return indexOf(sonos.getCurrentDevice()); }
int coordinatorIndex() {
    SonosDevice* cur = sonos.getCurrentDevice();
    if (!cur) return -1;
    return indexOf(sonos.groupCoordinatorFor(cur));
}
bool isMember(int idx) {
    const int coord = coordinatorIndex();
    if (coord < 0 || idx < 0) return false;
    SonosDevice* cur = sonos.getCurrentDevice();
    if (!sonos.isInMultiSpeakerGroup(cur)) return idx == selectedIndex();
    return sonos.isDeviceInGroup(idx, coord);
}
int members(int out[], int max) {
    if (!out || max <= 0) return 0;
    // Generic lambda: the discarded branch is only checked against a dependent type.
    return [&](auto& c) -> int {
    if constexpr (has_groupMembers<std::remove_reference_t<decltype(c)>>::value) {
        return c.groupMembers(out, max);
    } else {
        const int sel = selectedIndex();
        if (sel < 0) return 0;
        SonosDevice* cur = sonos.getCurrentDevice();
        if (!sonos.isInMultiSpeakerGroup(cur)) { out[0] = sel; return 1; }
        const int coord = coordinatorIndex();
        if (coord < 0) { out[0] = sel; return 1; }
        int n = 0;
        out[n++] = coord;
        const int cnt = sonos.getDeviceCount();
        for (int i = 0; i < cnt && n < max; i++) {
            if (i != coord && sonos.isDeviceInGroup(i, coord)) out[n++] = i;
        }
        return n;
    }
    }(sonos);
}
int count() {
    int tmp[MAX_SONOS_DEVICES];
    return members(tmp, MAX_SONOS_DEVICES);
}
bool name(int idx, char* buf, size_t n) {
    if (!buf || n == 0) return false;
    buf[0] = '\0';
    SonosDevice* d = sonos.getDevice(idx);
    if (!d) return false;
    SemaphoreHandle_t dm = sonos.getDeviceMutex();
    if (dm && xSemaphoreTake(dm, pdMS_TO_TICKS(30)) == pdTRUE) {
        snprintf(buf, n, "%s", d->roomName.c_str());
        xSemaphoreGive(dm);
    } else {
        snprintf(buf, n, "%s", d->ip.toString().c_str());   // lock busy: never a torn String
    }
    return true;
}
void groupLabel(char* buf, size_t n) {
    if (!buf || n == 0) return;
    buf[0] = '\0';
    const int coord = coordinatorIndex();
    if (coord < 0) return;
    char nm[48];
    name(coord, nm, sizeof(nm));
    const int cnt = count();
    if (cnt > 1) snprintf(buf, n, "%s + %d", nm, cnt - 1);
    else         snprintf(buf, n, "%s", nm);
}
int groupVolume() {
    return [&](auto& c) -> int {
    if constexpr (has_groupVolume<std::remove_reference_t<decltype(c)>>::value) {
        return c.groupVolume();
    } else {
        // setVolume() already addresses the group when the speaker is grouped,
        // and the selected speaker's volume is the one the poll keeps fresh.
        SonosDevice* cur = sonos.getCurrentDevice();
        return cur ? vring::clamp100(cur->volume) : 0;
    }
    }(sonos);
}
void setGroupVolume(int v) {
    v = vring::clamp100(v);
    [&](auto& c) {
        if constexpr (has_setGroupVolume<std::remove_reference_t<decltype(c)>>::value) c.setGroupVolume(v);
        else c.setVolume(v);
    }(sonos);
    if constexpr (!has_volumeState<SC>::value) fbBegin(-1, v);
}
bool deviceVolumeKnown(int idx) {
    return [&](auto& c) -> bool {
    if constexpr (has_deviceVolume<std::remove_reference_t<decltype(c)>>::value) {
        return c.deviceVolume(idx) >= 0;
    } else {
        // Only the selected speaker's volume is polled. The others hold a discovery
        // placeholder, so they read as unknown until the user sets them.
        return idx >= 0 && idx == selectedIndex();
    }
    }(sonos);
}
int deviceVolume(int idx) {
    return [&](auto& c) -> int {
    if constexpr (has_deviceVolume<std::remove_reference_t<decltype(c)>>::value) {
        return vring::clamp100(c.deviceVolume(idx));
    } else {
        SonosDevice* d = c.getDevice(idx);
        return d ? vring::clamp100(d->volume) : 0;
    }
    }(sonos);
}
void setDeviceVolume(int idx, int v) {
    v = vring::clamp100(v);
    sonos.setDeviceVolume(idx, v);   // exists on every controller version
    if constexpr (!has_volumeState<SC>::value) fbBegin(idx, v);
}
bool isMuted(int idx) {
    SonosDevice* d = sonos.getDevice(idx);
    return d ? d->isMuted : false;
}
void setMute(bool mute) { sonos.setMute(mute); }
VolState volumeState() {
    return [&](auto& c) -> VolState {
    if constexpr (has_volumeState<std::remove_reference_t<decltype(c)>>::value) {
        return (VolState)static_cast<int>(c.volumeState());
    } else {
        if (s_fb_target == -2) return VS_IDLE;
        const bool known = (s_fb_target == -1) || deviceVolumeKnown(s_fb_target);
        const int  seen  = (s_fb_target == -1) ? groupVolume() : deviceVolume(s_fb_target);
        const vring::VolConfirm::Phase p = s_fb.update(millis(), seen, known);
        if (p == vring::VolConfirm::IDLE) s_fb_target = -2;
        return (VolState)(int)p;
    }
    }(sonos);
}
void requestVolumeRefresh() {
    [&](auto& c) {
        if constexpr (has_requestVolumeRefresh<std::remove_reference_t<decltype(c)>>::value) c.requestVolumeRefresh();
        else (void)c;
    }(sonos);
    // Otherwise the polling task already refreshes the selected speaker's volume;
    // there is no non-blocking read for the others.
}
bool join(int idx) {
    const int coord = coordinatorIndex();
    if (coord < 0 || idx < 0 || idx == coord) return false;
    return sonos.joinGroupCascade(idx, coord) > 0;
}
bool leave(int idx) {
    if (idx < 0) return false;
    return sonos.leaveGroup(idx);
}
void refreshTopology() { sonos.refreshGroupTopology(true); }
}  // namespace uiso

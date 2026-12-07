/**
 * Adapter between the Amber player widgets and SonosController. See ui_sonos_adapter.h.
 */
#include <string.h>
#include <stdio.h>
#include "ui_common.h"
#include "ui_sonos_adapter.h"
#include "ui_volume_ring_logic.h"
namespace uiso {
namespace {
int indexOf(const SonosDevice* d) {
    if (!d) return -1;
    const int cnt = sonos.getDeviceCount();
    for (int i = 0; i < cnt; i++) if (sonos.getDevice(i) == d) return i;
    return -1;
}
// Group snapshot for the LVGL task: the controller is asked at most once per
// SNAP_TTL_MS (one 50 ms deviceMutex wait at worst), however many callers ask.
constexpr uint32_t SNAP_TTL_MS = 400;
struct GroupSnap {
    int      n = 0;
    int      idx[MAX_SONOS_DEVICES] = {0};
    uint32_t at = 0;
    bool     valid = false;
};
GroupSnap g_snap;
const GroupSnap& snap() {
    const uint32_t now = millis();
    if (!g_snap.valid || (uint32_t)(now - g_snap.at) >= SNAP_TTL_MS) {
        g_snap.n = sonos.groupMembers(g_snap.idx, MAX_SONOS_DEVICES);
        if (g_snap.n < 0) g_snap.n = 0;
        g_snap.at = now;
        g_snap.valid = true;
    }
    return g_snap;
}
}  // namespace
int selectedIndex() { return indexOf(sonos.getCurrentDevice()); }
// Coordinator first, so index 0 of the snapshot is the coordinator.
int coordinatorIndex() {
    const GroupSnap& g = snap();
    return g.n > 0 ? g.idx[0] : -1;
}
bool isMember(int idx) {
    if (idx < 0) return false;
    const GroupSnap& g = snap();
    for (int i = 0; i < g.n; i++) if (g.idx[i] == idx) return true;
    return false;
}
int members(int out[], int max) {
    if (!out || max <= 0) return 0;
    const GroupSnap& g = snap();
    const int n = g.n < max ? g.n : max;
    for (int i = 0; i < n; i++) out[i] = g.idx[i];
    return n;
}
int count() { return snap().n; }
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
int groupVolume() { return vring::clamp100(sonos.groupVolume()); }
void setGroupVolume(int v) { sonos.setGroupVolume(vring::clamp100(v)); }
// -1 from the controller means "not read yet and grouped".
bool deviceVolumeKnown(int idx) { return sonos.deviceVolume(idx) >= 0; }
int deviceVolume(int idx) { return vring::clamp100(sonos.deviceVolume(idx)); }
// Writes ONE room (RenderingControl on that speaker); never the group.
void setDeviceVolume(int idx, int v) { sonos.setDeviceVolume(idx, vring::clamp100(v)); }
bool isMuted(int idx) {
    SonosDevice* d = sonos.getDevice(idx);
    return d ? d->isMuted : false;
}
void setMute(bool mute) { sonos.setMute(mute); }
VolState volumeState(int idx) { return (VolState)(int)sonos.volumeState(idx); }
void requestVolumeRefresh() { sonos.requestVolumeRefresh(); }
bool join(int idx) {
    // Off the LVGL task: read the controller, never the LVGL-task snapshot.
    SonosDevice* cur = sonos.getCurrentDevice();
    const int coord = cur ? indexOf(sonos.groupCoordinatorFor(cur)) : -1;
    if (coord < 0 || idx < 0 || idx == coord) return false;
    return sonos.joinGroupCascade(idx, coord) > 0;
}
bool leave(int idx) {
    if (idx < 0) return false;
    return sonos.leaveGroup(idx);
}
void refreshTopology() { sonos.refreshGroupTopology(true); }
}  // namespace uiso

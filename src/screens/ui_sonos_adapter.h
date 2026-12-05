#pragma once
/**
 * Adapter between the Amber player widgets (volume ring, group picker) and
 * SonosController. The UI only talks to this namespace.
 *
 * Volume calls map one to one onto the SonosController volume pipeline: a member
 * target writes that speaker only, the group target writes the group volume.
 *
 * Indices are SonosController device indices. Call everything except join(),
 * leave() and refreshTopology() from the LVGL task; those three block on the
 * network and belong inside a uiOffloadStart work function.
 */
#include <stddef.h>
namespace uiso {
// Matches vring::VolConfirm::Phase.
enum VolState { VS_IDLE = 0, VS_PENDING = 1, VS_CONFIRMED = 2, VS_FAILED = 3 };
// Group of the selected speaker, coordinator first. Returns how many indices were written.
int  members(int out[], int max);
int  count();
// Room name of device idx into buf (never torn: copied under the device lock,
// the IP address when the lock is busy). False when idx is not a device.
bool name(int idx, char* buf, size_t n);
// "Living Room + 2", or the plain name for a single speaker.
void groupLabel(char* buf, size_t n);
int  groupVolume();
void setGroupVolume(int v);
int  deviceVolume(int idx);
// False when the speaker's own volume has not been read yet.
bool deviceVolumeKnown(int idx);
void setDeviceVolume(int idx, int v);
bool isMuted(int idx);
void setMute(bool mute);
// Where a volume write stands. idx -1 is the group target.
VolState volumeState(int idx);
void requestVolumeRefresh();
int  selectedIndex();       // the speaker the player controls, -1 if none
int  coordinatorIndex();    // coordinator of the selected speaker's group, -1 if none
bool isMember(int idx);     // idx is in the selected speaker's group
// Blocking. Not from the LVGL task.
bool join(int idx);
bool leave(int idx);
void refreshTopology();
}  // namespace uiso

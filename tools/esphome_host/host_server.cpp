// Host harness server for the ESPHome native API code under include/.
//
// Compiles esphome_session.h, esphome_entities.h and esphome_mdns.h unchanged
// and serves them on 127.0.0.1 so the real aioesphomeapi client and
// python-zeroconf (tools/esphome_host/check_client.py) can test them.
//
//   host_server <tcp-port> [--debug] [--quiet] [--udp-port N]
//               [--control --psk <base64-32-bytes> [--restart]]
//
// --quiet sends the initial states only and no periodic pushes, so the
// connection is idle and the client's own 20 s keepalive Ping must fire.
//
// --control turns on the Noise session (Noise_NNpsk0, key from --psk) and the
// control entities, the same mode the firmware enters with "Allow Home
// Assistant control" on. Commands go through the real Session, esphome_noise.h
// and ha_ctl::Ring into a FakeSonos: a small state struct that mirrors the
// decision tables of execute() in src/ha_control.cpp and prints every action to
// stderr as "[fake] <cmd> <arg>". --restart lists the Restart button (the
// firmware's "Allow restart from HA"); the fake only logs "[fake] restart".
// Session drops are printed as "[harness] drops total=N reason=n ...".
//
// Prints "READY" once listening. One client at a time. A fake snapshot
// changes every second. The mDNS part is a plain UDP socket on --udp-port
// (no multicast): a query is parsed with parseQuery and the reply built with
// buildResponse is sent back to the sender. This is a host test tool, not
// firmware: blocking-free poll() loop, no radio gates.
//
// Build: g++ -std=gnu++17 -Wall -Wextra -Iinclude -o /tmp/esphome_host_server \
//        tools/esphome_host/host_server.cpp
// FIRMWARE_VERSION is passed with -D by run.sh (read from include/ui_common.h).

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "esphome_entities.h"
#include "esphome_mdns.h"
#include "esphome_session.h"
#include "ha_control_logic.h"

#ifndef FIRMWARE_VERSION
#define FIRMWARE_VERSION "0.0.0-harness"
#endif

using namespace esphome;

static uint32_t nowMs() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)(ts.tv_sec * 1000u + ts.tv_nsec / 1000000u);
}

static int listenTcp(uint16_t port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    sockaddr_in a = {};
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(fd, (sockaddr*)&a, sizeof(a)) < 0 || listen(fd, 1) < 0) {
        close(fd);
        return -1;
    }
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
    return fd;
}

static int bindUdp(uint16_t port) {
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return -1;
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    sockaddr_in a = {};
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(fd, (sockaddr*)&a, sizeof(a)) < 0) {
        close(fd);
        return -1;
    }
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
    return fd;
}

// ---------------------------------------------------------------------------
// FakeSonos: the panel side of the control bridge. Mirrors execute() in
// src/ha_control.cpp; the parsing, security gate, rate limit, URL validation,
// option lists, ring coalescing and media action table are the shipped headers.
// ---------------------------------------------------------------------------
struct FakeSonos {
    static const int kDevices = 4;
    static const int kGroup = 3;  // devices 0..2 form the group, coordinator first
    static const int kFavs = 3;
    static const int kRecents = 2;
    const char* devices[kDevices] = {"Living Room", "Kitchen", "Bedroom", "Office"};
    int dev_volume[kDevices] = {25, 30, 35, 20};
    const char* favs[kFavs] = {"Jazz Radio", "Morning News", "Chill Mix"};
    const char* recents[kRecents] = {"Evening Playlist", "Podcast Daily"};
    bool playing = false;
    bool muted = false;
    int group_volume = 30;
    int selected = 0;
    int sel_fav = -1;
    int sel_rec = -1;
    char now_playing[64] = "Nothing playing";
    ha_ctl::MediaTracker tracker;
    uint8_t media_state = ha_ctl::MP_PAUSED;
    unsigned executed = 0;
    void refreshMedia() {
        media_state = tracker.update(false, playing ? ha_ctl::TR_PLAYING : ha_ctl::TR_PAUSED);
    }
};
static FakeSonos fake;
static ha_ctl::Ring ring;
static ha_ctl::OptionList g_opts[kSelectCount];
static bool g_control = false;

static void buildFakeOptions() {
    uint32_t refs[FakeSonos::kDevices];
    for (int i = 0; i < FakeSonos::kDevices; i++) refs[i] = fnv1(fake.devices[i]);
    ha_ctl::buildOptions(&g_opts[0], fake.devices, refs, FakeSonos::kDevices);
    uint32_t fr[FakeSonos::kFavs];
    for (int i = 0; i < FakeSonos::kFavs; i++) fr[i] = fnv1(fake.favs[i]);
    ha_ctl::buildOptions(&g_opts[1], fake.favs, fr, FakeSonos::kFavs);
    uint32_t rr[FakeSonos::kRecents];
    for (int i = 0; i < FakeSonos::kRecents; i++) rr[i] = fnv1(fake.recents[i]);
    ha_ctl::buildOptions(&g_opts[2], fake.recents, rr, FakeSonos::kRecents);
}

static ha_ctl::Drop cmdSink(void*, const ha_ctl::Cmd& c, const char* text, size_t len) {
    return ring.push(c, text, len);
}

static void startTile(bool favorite, int idx) {
    fake.playing = true;
    fake.sel_fav = favorite ? idx : -1;
    fake.sel_rec = favorite ? -1 : idx;
    snprintf(fake.now_playing, sizeof(fake.now_playing), "%s",
             favorite ? fake.favs[idx] : fake.recents[idx]);
}

// Same decision table as execute() in src/ha_control.cpp, on the fake.
static uint8_t execute(const ha_ctl::Cmd& c, const char* text, uint32_t now, bool restart_ok) {
    if (ha_ctl::isStale(c.recv_ms, now)) return ha_ctl::DROP_STALE;
    switch (c.kind) {
        case ha_ctl::CMD_PLAY:
            if (fake.playing) return ha_ctl::DROP_NONE;
            fake.playing = true;
            fprintf(stderr, "[fake] play\n");
            return ha_ctl::DROP_NONE;
        case ha_ctl::CMD_PAUSE:
            if (!fake.playing) return ha_ctl::DROP_NONE;
            fake.playing = false;
            fprintf(stderr, "[fake] pause\n");
            return ha_ctl::DROP_NONE;
        case ha_ctl::CMD_NEXT: fprintf(stderr, "[fake] next\n"); return ha_ctl::DROP_NONE;
        case ha_ctl::CMD_PREVIOUS: fprintf(stderr, "[fake] previous\n"); return ha_ctl::DROP_NONE;
        case ha_ctl::CMD_MUTE:
            fake.muted = c.arg != 0;
            fprintf(stderr, "[fake] mute %d\n", (int)(c.arg != 0));
            return ha_ctl::DROP_NONE;
        case ha_ctl::CMD_VOLUME_UP:
        case ha_ctl::CMD_VOLUME_DOWN: {
            int d = c.kind == ha_ctl::CMD_VOLUME_UP ? 5 : -5;
            int v = fake.group_volume + d;
            fake.group_volume = v < 0 ? 0 : v > 100 ? 100 : v;
            fprintf(stderr, "[fake] volume_step %d\n", d);
            return ha_ctl::DROP_NONE;
        }
        case ha_ctl::CMD_VOLUME:
            if (c.arg < 0 || c.arg > 100) return ha_ctl::DROP_BAD_ARG;
            fake.group_volume = c.arg;
            fprintf(stderr, "[fake] volume %d\n", (int)c.arg);
            return ha_ctl::DROP_NONE;
        case ha_ctl::CMD_ROOM_VOLUME:
            if (c.arg < 0 || c.arg > 100) return ha_ctl::DROP_BAD_ARG;
            if (c.slot >= FakeSonos::kGroup) return ha_ctl::DROP_SLOT_UNUSED;
            fake.dev_volume[c.slot] = c.arg;
            fprintf(stderr, "[fake] room_volume %d %d\n", (int)c.slot + 1, (int)c.arg);
            return ha_ctl::DROP_NONE;
        case ha_ctl::CMD_SPEAKER_SELECT:
            if (c.arg < 0 || c.arg >= FakeSonos::kDevices ||
                fnv1(fake.devices[c.arg]) != c.key)
                return ha_ctl::DROP_UNKNOWN_OPTION;
            fake.selected = c.arg;
            fprintf(stderr, "[fake] select_speaker %s\n", fake.devices[c.arg]);
            return ha_ctl::DROP_NONE;
        case ha_ctl::CMD_FAVORITE:
            if (c.arg < 0 || c.arg >= FakeSonos::kFavs || fnv1(fake.favs[c.arg]) != c.key)
                return ha_ctl::DROP_UNKNOWN_OPTION;
            startTile(true, c.arg);
            fprintf(stderr, "[fake] favorite %d\n", (int)c.arg);
            return ha_ctl::DROP_NONE;
        case ha_ctl::CMD_RECENT:
            if (c.arg < 0 || c.arg >= FakeSonos::kRecents ||
                fnv1(fake.recents[c.arg]) != c.key)
                return ha_ctl::DROP_UNKNOWN_OPTION;
            startTile(false, c.arg);
            fprintf(stderr, "[fake] recent %d\n", (int)c.arg);
            return ha_ctl::DROP_NONE;
        case ha_ctl::CMD_PLAY_MEDIA: {
            // The firmware never logs the URL; the fake logs scheme and length only.
            bool https = text && (text[4] == 's' || text[4] == 'S');
            fake.playing = true;
            fake.sel_fav = fake.sel_rec = -1;
            snprintf(fake.now_playing, sizeof(fake.now_playing), "Media URL");
            fprintf(stderr, "[fake] play_media scheme=%s len=%u\n", https ? "https" : "http",
                    (unsigned)(text ? strlen(text) : 0));
            return ha_ctl::DROP_NONE;
        }
        case ha_ctl::CMD_RESTART:
            if (!restart_ok) return ha_ctl::DROP_UNSUPPORTED;
            fprintf(stderr, "[fake] restart\n");
            return ha_ctl::DROP_NONE;
        default: return ha_ctl::DROP_UNSUPPORTED;
    }
}

// Pops at most 2 commands per pass, like haControlTick(). Returns how many ran.
static int drainRing(uint32_t now, bool restart_ok) {
    int n = 0;
    for (int i = 0; i < 2; i++) {
        ha_ctl::Cmd c;
        static char text[HA_URL_MAX + 1];
        if (!ring.pop(&c, text, sizeof(text))) break;
        uint8_t drop = execute(c, text, now, restart_ok);
        if (drop != ha_ctl::DROP_NONE) {
            ring.noteDrop(drop);
            fprintf(stderr, "[harness] executor drop=%s\n", ha_ctl::dropName(drop));
        } else {
            fake.executed++;
        }
        n++;
    }
    fake.refreshMedia();
    return n;
}

static int b64val(char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

// 44 characters of base64 with one '=' -> 32 bytes.
static bool decodePsk(const char* s, uint8_t out[32]) {
    if (strlen(s) != 44 || s[43] != '=') return false;
    uint8_t buf[33];
    size_t o = 0;
    for (int i = 0; i < 44; i += 4) {
        int v[4];
        for (int k = 0; k < 4; k++) {
            if (s[i + k] == '=') v[k] = 0;
            else if ((v[k] = b64val(s[i + k])) < 0) return false;
        }
        buf[o++] = (uint8_t)((v[0] << 2) | (v[1] >> 4));
        if (o < 33) buf[o++] = (uint8_t)((v[1] << 4) | (v[2] >> 2));
        if (o < 33) buf[o++] = (uint8_t)((v[2] << 6) | v[3]);
    }
    memcpy(out, buf, 32);
    return true;
}

static bool randomBytes(uint8_t* out, size_t n) {
    FILE* f = fopen("/dev/urandom", "rb");
    if (!f) return false;
    size_t r = fread(out, 1, n, f);
    fclose(f);
    return r == n;
}

static int sinkSend(void* ctx, const uint8_t* data, size_t len) {
    int fd = *(int*)ctx;
    ssize_t n = send(fd, data, len, 0);
    if (n >= 0) return (int)n;
    if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) return 0;
    return -1;
}

// Values change every second so state pushes can be observed. The text
// changes every 3 s and contains multi-byte UTF-8. sync_daily_age is always
// unavailable to exercise missing_state.
static void fillSnapshot(HaSnapshot& s, uint32_t now_ms, uint32_t start_ms,
                         bool control = false) {
    uint32_t sec = (now_ms - start_ms) / 1000u;
    s.clear();
    char buf[96];
    snprintf(buf, sizeof(buf), "Beyonc\xC3\xA9 - Track %u \xE2\x99\xAA", (unsigned)(sec / 3u));
    copyText(s.now_playing, sizeof(s.now_playing), buf);
    s.playing = (sec / 5u) % 2u == 0;
    copyText(s.speaker, sizeof(s.speaker), "Living Room");
    s.volume = (float)(20u + sec % 30u);
    s.wifi_rssi = -50.0f - (float)((sec * 4u) % 40u);
    s.uptime_s = sec;
    s.heap_free = 200000u + 1024u * (sec % 7u);
    s.heap_min = 150000u;
    s.heap_largest = 120000u;
    s.dma_free = 60000u + 1024u * (sec % 5u);
    s.psram_free = 20u * 1024u * 1024u;
    for (int i = 0; i < kStackCount; i++) s.stack[i] = 1000u + 100u * (uint32_t)i;
    copyText(s.reset_reason, sizeof(s.reset_reason), "power on");
    copyText(s.reboot_history, sizeof(s.reboot_history), "power on 12s; software 3600s");
    s.unexpected_reboots = 1;
    s.wifi_reconnects = 2;
    s.discovery_runs = 3;
    s.art_dma_aborts = 4;
    s.dma_recoveries = 5;
    s.ha_shed_events = 6;
    s.ha_tx_deferrals = sec;
    s.speaker_count = 7;
    s.sync_refresh_age_s = sec;
    s.sync_daily_age_s = 0;
    s.coredump_present = false;
    copyText(s.supervisor_state, sizeof(s.supervisor_state), "OK");
    s.supervisor_actions = 0;
    s.cmd_dropped = 0;
    copyText(s.cmd_last_drop, sizeof(s.cmd_last_drop), "none");
    s.flushes_per_min = 1;
    s.soap_per_min = 2;
    s.dma_min = 50000;
    s.psram_min = 19u * 1024u * 1024u;
    copyText(s.source, sizeof(s.source), "Idle");
    s.conn_state = ha_ctl::CS_OK;
    for (int i = 0; i < E_COUNT; i++) s.setValid(i, i != E_SYNC_DAILY_AGE);
    for (int i = E_SONOS; i <= E_RESTART; i++) s.setValid(i, false);
    if (!control) return;
    // Control mode: the panel-facing values come from the fake, not the clock.
    s.playing = fake.playing;
    copyText(s.speaker, sizeof(s.speaker), fake.devices[fake.selected]);
    s.volume = (float)fake.group_volume;
    copyText(s.now_playing, sizeof(s.now_playing), fake.now_playing);
    copyText(s.source, sizeof(s.source), fake.playing ? "Spotify" : "Idle");
    s.media_state = fake.media_state;
    s.muted = fake.muted;
    s.group_volume = (float)fake.group_volume;
    s.setValid(E_SONOS, true);
    s.setValid(E_VOLUME_SET, true);
    for (int k = 0; k < FakeSonos::kGroup; k++) {
        copyText(s.slot_name[k], sizeof(s.slot_name[k]), fake.devices[k]);
        s.slot_volume[k] = (float)fake.dev_volume[k];
        s.slot_valid |= (uint8_t)(1u << k);
        s.setValid(E_ROOM_NAME_1 + k, true);
        s.setValid(E_ROOM_VOLUME_1 + k, true);
    }
    s.selected_speaker = (uint8_t)fake.selected;
    s.select_index[0] = (uint8_t)fake.selected;
    s.setValid(E_SPEAKER_SELECT, true);
    s.select_index[1] = 255;
    s.select_index[2] = 255;
    if (fake.playing && fake.sel_fav >= 0) {
        s.select_index[1] = (uint8_t)fake.sel_fav;
        s.setValid(E_FAVORITE_SELECT, true);
    }
    if (fake.playing && fake.sel_rec >= 0) {
        s.select_index[2] = (uint8_t)fake.sel_rec;
        s.setValid(E_RECENT_SELECT, true);
    }
}

int main(int argc, char** argv) {
    signal(SIGPIPE, SIG_IGN);
    if (argc < 2) {
        fprintf(stderr,
                "usage: %s <tcp-port> [--debug] [--quiet] [--udp-port N] [--control --psk <b64>] "
                "[--restart]\n",
                argv[0]);
        return 2;
    }
    uint16_t port = (uint16_t)atoi(argv[1]);
    uint16_t udp_port = 0;
    bool debug = false;
    bool quiet = false;
    bool restart = false;
    uint8_t psk[32] = {};
    bool have_psk = false;
    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "--debug")) debug = true;
        else if (!strcmp(argv[i], "--quiet")) quiet = true;
        else if (!strcmp(argv[i], "--control")) g_control = true;
        else if (!strcmp(argv[i], "--restart")) restart = true;
        else if (!strcmp(argv[i], "--psk") && i + 1 < argc) {
            if (!decodePsk(argv[++i], psk)) {
                fprintf(stderr, "--psk must be base64 of 32 bytes\n");
                return 2;
            }
            have_psk = true;
        }
        else if (!strcmp(argv[i], "--udp-port") && i + 1 < argc) udp_port = (uint16_t)atoi(argv[++i]);
        else {
            fprintf(stderr, "unknown argument %s\n", argv[i]);
            return 2;
        }
    }

    if (g_control && !have_psk) {
        fprintf(stderr, "--control needs --psk\n");
        return 2;
    }
    if (g_control) buildFakeOptions();
    static const uint8_t mac[6] = {0x24, 0xEC, 0x4A, 0x12, 0x34, 0x56};
    static char mac_colon[18], mac_hex[13], instance[16];
    mdns::formatMacColon(mac, mac_colon);
    mdns::formatMacHex(mac, mac_hex);
    mdns::formatInstance(mac, instance);

    DeviceIdentity id = {};
    id.name = instance;
    id.friendly_name = "SonosESP Panel";
    id.mac = mac_colon;
    id.esphome_version = FIRMWARE_VERSION;
    id.compilation_time = __DATE__ " " __TIME__;
    id.model = "JC4880P443C 4in (ESP32-P4 v1.3)";
    id.manufacturer = "SonosESP";
    id.project_name = "OpenSurface.SonosESP";
    id.project_version = FIRMWARE_VERSION;

    int lfd = listenTcp(port);
    if (lfd < 0) {
        fprintf(stderr, "cannot listen on 127.0.0.1:%u: %s\n", port, strerror(errno));
        return 1;
    }
    int ufd = -1;
    if (udp_port) {
        ufd = bindUdp(udp_port);
        if (ufd < 0) {
            fprintf(stderr, "cannot bind udp 127.0.0.1:%u: %s\n", udp_port, strerror(errno));
            return 1;
        }
    }

    static Session session;
    static HaSnapshot snap;
    int cfd = -1;
    uint32_t start = nowMs();
    uint32_t last_tick = 0;
    uint32_t connected_at = 0;
    unsigned pings_seen = 0;
    uint32_t last_drops = 0;
    mdns::Host host = {instance, {127, 0, 0, 1}, HA_PORT, mac_hex};
    host.port = port;

    printf("READY\n");
    fflush(stdout);

    for (;;) {
        pollfd fds[3];
        int n = 0;
        fds[n++] = {lfd, POLLIN, 0};
        int ci = -1, ui = -1;
        if (cfd >= 0) {
            ci = n;
            fds[n++] = {cfd, (short)(POLLIN | (session.hasPendingOutput() ? POLLOUT : 0)), 0};
        }
        if (ufd >= 0) {
            ui = n;
            fds[n++] = {ufd, POLLIN, 0};
        }
        poll(fds, (nfds_t)n, 100);
        uint32_t now = nowMs();
        Sink sink = {sinkSend, &cfd};

        if (fds[0].revents & POLLIN) {
            int fd = accept(lfd, nullptr, nullptr);
            if (fd >= 0) {
                if (cfd >= 0) {
                    close(fd);  // one client at a time
                } else {
                    cfd = fd;
                    fcntl(cfd, F_SETFL, fcntl(cfd, F_GETFL, 0) | O_NONBLOCK);
                    int one = 1;
                    setsockopt(cfd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
                    if (g_control) {
                        uint8_t eph[32];
                        if (!randomBytes(eph, sizeof(eph))) {
                            fprintf(stderr, "no random bytes\n");
                            return 1;
                        }
                        session.begin(debug, id, true, psk, eph, restart);
                        memset(eph, 0, sizeof(eph));
                        ring.reset();
                        session.setOptionSources(&g_opts[0], &g_opts[1], &g_opts[2]);
                        session.setCommandSink(CommandSink{cmdSink, nullptr});
                        last_drops = 0;
                    } else {
                        session.begin(debug, id);
                    }
                    fillSnapshot(snap, now, start, g_control);
                    session.setSnapshot(&snap);
                    connected_at = now;
                    last_tick = now;
                    pings_seen = 0;
                    fprintf(stderr, "[harness] client connected debug=%d control=%d entities=%d\n",
                            (int)debug, (int)g_control, session.entityTotal());
                }
            }
        }

        if (ci >= 0 && cfd >= 0) {
            if (fds[ci].revents & (POLLIN | POLLHUP | POLLERR)) {
                uint8_t buf[512];
                ssize_t r = recv(cfd, buf, sizeof(buf), 0);
                if (r > 0) {
                    // Count Ping requests (type 7, empty payload: 00 00 07).
                    for (ssize_t i = 0; i + 2 < r; i++)
                        if (buf[i] == 0x00 && buf[i + 1] == 0x00 && buf[i + 2] == 0x07) {
                            pings_seen++;
                            fprintf(stderr, "[harness] ping %u at +%u ms\n", pings_seen,
                                    (unsigned)(now - connected_at));
                        }
                    session.feed(buf, (size_t)r, sink, now);
                } else if (r == 0 || (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
                    fprintf(stderr, "[harness] client gone (recv=%zd)\n", r);
                    close(cfd);
                    cfd = -1;
                }
            }
        }

        if (cfd >= 0 && g_control) {
            // Commands queued by the session run now; the new state goes out at once.
            if (drainRing(now, restart) > 0) {
                fillSnapshot(snap, now, start, true);
                session.pushStates(sink, now);
            }
            uint32_t td = session.droppedCommands();
            if (td != last_drops) {
                last_drops = td;
                fprintf(stderr, "[harness] drops total=%u", (unsigned)td);
                for (uint8_t r = 1; r < ha_ctl::DROP_COUNT; r++)
                    if (session.dropCount(r))
                        fprintf(stderr, " %s=%u", ha_ctl::dropName(r), (unsigned)session.dropCount(r));
                fprintf(stderr, "\n");
            }
        }
        if (cfd >= 0) {
            if (now - last_tick >= (g_control ? session.pushIntervalMs(now) : 1000u)) {
                last_tick = now;
                fillSnapshot(snap, now, start, g_control);
                if (quiet) session.flush(sink, now);
                else session.pushStates(sink, now);
            } else {
                session.flush(sink, now);
            }
            if (!session.helloDone() && now - connected_at >= HA_HELLO_TIMEOUT_MS) {
                fprintf(stderr, "[harness] no Hello within %d ms, closing\n", HA_HELLO_TIMEOUT_MS);
                close(cfd);
                cfd = -1;
            } else if (session.closed()) {
                fprintf(stderr, "[harness] session closed reason=%d pings=%u\n",
                        (int)session.closeReason(), pings_seen);
                shutdown(cfd, SHUT_WR);
                close(cfd);
                cfd = -1;
            }
        }

        if (ui >= 0 && (fds[ui].revents & POLLIN)) {
            uint8_t pkt[1500];
            sockaddr_in from = {};
            socklen_t fl = sizeof(from);
            ssize_t r = recvfrom(ufd, pkt, sizeof(pkt), 0, (sockaddr*)&from, &fl);
            if (r > 0) {
                uint8_t want = mdns::parseQuery(pkt, (size_t)r, instance);
                uint8_t out[512];
                size_t sz = want ? mdns::buildResponse(want, host, 120, out, sizeof(out)) : 0;
                fprintf(stderr, "[harness] mdns query len=%zd want=0x%02x reply=%zu\n", r, want, sz);
                if (sz) sendto(ufd, out, sz, 0, (sockaddr*)&from, fl);
            }
        }
    }
}

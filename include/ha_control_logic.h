#pragma once
/**
 * Home Assistant control: the decisions that do not need the panel.
 * Framework-free and allocation-free (no Arduino, FreeRTOS, LVGL), so the host
 * tests cover it (test/test_ha_control).
 *
 * Contents: command ring with coalescing and drop reasons, token bucket,
 * media URL validator, float conversions, select option builder, media state
 * mapping, connection state, panel-in-use / stale / relist rules.
 *
 * Nothing here executes a command. The session (esphome_session.h) validates
 * and enqueues; mainAppTask pops and calls the Sonos, favorites and UI code.
 * All time arithmetic is unsigned subtraction, so it survives millis() wrapping
 * at 2^32.
 */

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "esphome_proto.h"
#include "ha_config.h"

namespace ha_ctl {

// ---------------------------------------------------------------------------
// Drop reasons and command kinds
// ---------------------------------------------------------------------------

enum Drop : uint8_t {
    DROP_NONE = 0,
    DROP_BAD_ARG,
    DROP_NOT_SECURE,
    DROP_DISABLED,
    DROP_RATE,
    DROP_RING_FULL,
    DROP_BUSY,
    DROP_STALE,
    DROP_LINK_DOWN,
    DROP_PANEL_IN_USE,
    DROP_UNKNOWN_OPTION,
    DROP_SLOT_UNUSED,
    DROP_UNSUPPORTED,
    DROP_COUNT
};

inline const char* dropName(uint8_t d) {
    static const char* const kNames[DROP_COUNT] = {
        "none",        "bad_arg",    "not_secure", "disabled",         "rate",
        "ring_full",   "busy",       "stale",      "link_down",        "panel_in_use",
        "unknown_option", "slot_unused", "unsupported"};
    return d < DROP_COUNT ? kNames[d] : "none";
}

enum CmdKind : uint8_t {
    CMD_NONE = 0,
    CMD_PLAY,
    CMD_PAUSE,
    CMD_NEXT,
    CMD_PREVIOUS,
    CMD_MUTE,           // arg 1 mute, 0 unmute
    CMD_VOLUME_UP,
    CMD_VOLUME_DOWN,
    CMD_VOLUME,         // arg 0..100, the selected group
    CMD_ROOM_VOLUME,    // slot 0..7, arg 0..100
    CMD_SPEAKER_SELECT, // arg = device index captured at listing, text = room name
    CMD_FAVORITE,       // arg = favorite index, key = favorite key
    CMD_RECENT,         // arg = recent index, key = recent key
    CMD_PLAY_MEDIA,     // text = validated URL
    CMD_RESTART,
    CMD_KIND_COUNT
};

struct Cmd {
    uint8_t kind;
    uint8_t slot;
    int32_t arg;
    uint32_t key;
    uint32_t recv_ms;
};

// ---------------------------------------------------------------------------
// Command ring: HA_CTL_SLOTS entries, FIFO, newest wins for kinds that set a
// target. One URL buffer and one option buffer: coalescing keeps at most one
// queued command of each text-carrying kind, so one buffer each is enough.
// Not thread safe: the firmware holds s_mtx around every call.
// ---------------------------------------------------------------------------

class Ring {
public:
    Ring() { reset(); }

    void reset() {
        head_ = 0;
        count_ = 0;
        memset(q_, 0, sizeof(q_));
        url_[0] = 0;
        opt_[0] = 0;
        memset(dropped_, 0, sizeof(dropped_));
        total_dropped_ = 0;
        last_drop_ = DROP_NONE;
    }

    int size() const { return (int)count_; }
    uint32_t dropped(uint8_t reason) const { return reason < DROP_COUNT ? dropped_[reason] : 0; }
    uint32_t totalDropped() const { return total_dropped_; }
    uint8_t lastDrop() const { return last_drop_; }

    void noteDrop(uint8_t reason) {
        if (reason == DROP_NONE || reason >= DROP_COUNT) return;
        dropped_[reason]++;
        total_dropped_++;
        last_drop_ = reason;
    }

    // Enqueues c. text is the URL (CMD_PLAY_MEDIA) or the room name
    // (CMD_SPEAKER_SELECT), else ignored. Returns DROP_NONE when queued or
    // merged, else the reason (also counted).
    Drop push(const Cmd& c, const char* text = nullptr, size_t text_len = 0) {
        if (c.kind == CMD_NONE || c.kind >= CMD_KIND_COUNT) return drop(DROP_BAD_ARG);
        if (c.kind == CMD_PLAY_MEDIA && (!text || !text_len || text_len > HA_URL_MAX))
            return drop(DROP_BAD_ARG);
        if (c.kind == CMD_SPEAKER_SELECT && text_len > HA_OPT_LEN) return drop(DROP_BAD_ARG);
        for (size_t i = 0; i < count_; i++) {
            Cmd& q = q_[(head_ + i) % HA_CTL_SLOTS];
            if (!replaces(q, c)) continue;
            q = c;
            storeText(c.kind, text, text_len);
            return DROP_NONE;
        }
        if (count_ > 0 && isTransport(c.kind)) {
            const Cmd& tail = q_[(head_ + count_ - 1) % HA_CTL_SLOTS];
            if (tail.kind == c.kind && tail.arg == c.arg) return DROP_NONE;  // identical pair
        }
        if (count_ >= HA_CTL_SLOTS) return drop(DROP_RING_FULL);
        q_[(head_ + count_) % HA_CTL_SLOTS] = c;
        count_++;
        storeText(c.kind, text, text_len);
        return DROP_NONE;
    }

    // Removes the oldest command. text receives the URL or room name for the
    // kinds that carry one (cap bytes including the NUL); else it is emptied.
    bool pop(Cmd* c, char* text, size_t cap) {
        if (!count_) return false;
        *c = q_[head_];
        head_ = (head_ + 1) % HA_CTL_SLOTS;
        count_--;
        if (text && cap) {
            const char* src = c->kind == CMD_PLAY_MEDIA      ? url_
                              : c->kind == CMD_SPEAKER_SELECT ? opt_
                                                              : "";
            size_t n = strlen(src);
            if (n > cap - 1) n = cap - 1;
            memcpy(text, src, n);
            text[n] = 0;
        }
        return true;
    }

private:
    static bool isTransport(uint8_t k) {
        return k == CMD_PLAY || k == CMD_PAUSE || k == CMD_NEXT || k == CMD_PREVIOUS ||
               k == CMD_MUTE || k == CMD_VOLUME_UP || k == CMD_VOLUME_DOWN;
    }
    static bool replaces(const Cmd& queued, const Cmd& n) {
        if (queued.kind != n.kind) return false;
        switch (n.kind) {
            case CMD_VOLUME:
            case CMD_SPEAKER_SELECT:
            case CMD_FAVORITE:
            case CMD_RECENT:
            case CMD_PLAY_MEDIA: return true;
            case CMD_ROOM_VOLUME: return queued.slot == n.slot;
            default: return false;
        }
    }
    void storeText(uint8_t kind, const char* text, size_t n) {
        if (kind == CMD_PLAY_MEDIA) {
            memcpy(url_, text, n);
            url_[n] = 0;
        } else if (kind == CMD_SPEAKER_SELECT) {
            if (text && n) memcpy(opt_, text, n);
            opt_[text ? n : 0] = 0;
        }
    }
    Drop drop(Drop r) {
        noteDrop(r);
        return r;
    }

    Cmd q_[HA_CTL_SLOTS];
    size_t head_, count_;
    char url_[HA_URL_MAX + 1];
    char opt_[HA_OPT_LEN + 1];
    uint32_t dropped_[DROP_COUNT];
    uint32_t total_dropped_;
    uint8_t last_drop_;
};

// ---------------------------------------------------------------------------
// Token bucket: integer millitokens, wrap-safe. Starts full.
// ---------------------------------------------------------------------------

class TokenBucket {
public:
    TokenBucket() { reset(0); }
    void reset(uint32_t now_ms) {
        tokens_ = HA_BUCKET_CAPACITY_MT;
        last_ = now_ms;
    }
    bool allow(uint32_t now_ms) {
        uint32_t elapsed = now_ms - last_;
        last_ = now_ms;
        uint64_t t = (uint64_t)tokens_ + (uint64_t)elapsed * HA_BUCKET_REFILL_MT_PER_MS;
        if (t > HA_BUCKET_CAPACITY_MT) t = HA_BUCKET_CAPACITY_MT;
        tokens_ = (uint32_t)t;
        if (tokens_ < HA_BUCKET_COST_MT) return false;
        tokens_ -= HA_BUCKET_COST_MT;
        return true;
    }
    uint32_t millitokens() const { return tokens_; }

private:
    uint32_t tokens_;
    uint32_t last_;
};

// ---------------------------------------------------------------------------
// Media URL validator. Accepts http:// and https:// URLs of 1..HA_URL_MAX bytes
// without control characters, userinfo or a loopback / unspecified /
// link-local host. Whether the Sonos can reach the host is not checked.
// ---------------------------------------------------------------------------

namespace detail {
inline bool ieq(const char* a, const char* b, size_t n) {
    for (size_t i = 0; i < n; i++) {
        char x = a[i], y = b[i];
        if (x >= 'A' && x <= 'Z') x = (char)(x + 32);
        if (y >= 'A' && y <= 'Z') y = (char)(y + 32);
        if (x != y) return false;
    }
    return true;
}
}  // namespace detail

inline bool validateMediaUrl(const char* s, size_t n) {
    if (!s || n == 0 || n > HA_URL_MAX) return false;
    for (size_t i = 0; i < n; i++) {
        uint8_t c = (uint8_t)s[i];
        if (c < 0x20 || c == 0x7F) return false;
    }
    size_t i;
    if (n >= 7 && detail::ieq(s, "http://", 7)) i = 7;
    else if (n >= 8 && detail::ieq(s, "https://", 8)) i = 8;
    else return false;
    size_t a = i;  // end of the authority
    while (a < n && s[a] != '/' && s[a] != '?' && s[a] != '#') a++;
    if (a == i) return false;
    for (size_t k = i; k < a; k++)
        if (s[k] == '@' || s[k] == ' ' || s[k] == '\\') return false;
    const char* h;
    size_t hl;
    size_t port_at;  // index of ':' that starts a port, or a when none
    if (s[i] == '[') {
        size_t close = i + 1;
        while (close < a && s[close] != ']') close++;
        if (close >= a) return false;
        h = s + i + 1;
        hl = close - i - 1;
        port_at = close + 1;
        if (port_at < a && s[port_at] != ':') return false;
    } else {
        size_t e = i;
        while (e < a && s[e] != ':') e++;
        h = s + i;
        hl = e - i;
        port_at = e;
    }
    if (hl == 0) return false;
    if (port_at < a) {
        size_t p = port_at + 1;
        if (p >= a || a - p > 5) return false;
        for (; p < a; p++)
            if (s[p] < '0' || s[p] > '9') return false;
    }
    if (hl == 9 && detail::ieq(h, "localhost", 9)) return false;
    if (hl == 10 && detail::ieq(h, "localhost.", 10)) return false;
    if (hl == 7 && memcmp(h, "0.0.0.0", 7) == 0) return false;
    if (hl >= 4 && memcmp(h, "127.", 4) == 0) return false;
    if (hl >= 8 && memcmp(h, "169.254.", 8) == 0) return false;
    if (hl == 3 && memcmp(h, "::1", 3) == 0) return false;
    if (hl == 2 && memcmp(h, "::", 2) == 0) return false;
    return true;
}

// ---------------------------------------------------------------------------
// Float conversions
// ---------------------------------------------------------------------------

// MediaPlayerCommand.volume (0..1): finite, clamped, rounded to a percent.
inline bool volumeFromFloat(float f, int* out) {
    if (!isfinite(f)) return false;
    double v = f;
    if (v < 0.0) v = 0.0;
    if (v > 1.0) v = 1.0;
    *out = (int)floor(v * 100.0 + 0.5);
    return true;
}

// NumberCommand.state (0..100): finite and in range, else refused (not clamped).
inline bool numberFromFloat(float f, int* out) {
    if (!isfinite(f)) return false;
    double v = f;
    if (v < 0.0 || v > 100.0) return false;
    *out = (int)floor(v + 0.5);
    return true;
}

// ---------------------------------------------------------------------------
// Select options
// ---------------------------------------------------------------------------

struct OptionList {
    uint8_t count;
    bool placeholder;       // the single option "None" of an empty list
    uint16_t omitted;       // names left out by the count or byte cap
    char text[HA_OPT_MAX][HA_OPT_LEN + 1];
    uint32_t ref[HA_OPT_MAX];   // opaque key the builder's caller supplied
    int16_t src[HA_OPT_MAX];    // index in the caller's list; -1 for the placeholder

    void clear() { memset(this, 0, sizeof(*this)); }
};

namespace detail {
inline bool optExists(const OptionList& l, const char* s) {
    for (uint8_t i = 0; i < l.count; i++)
        if (strcmp(l.text[i], s) == 0) return true;
    return false;
}
}  // namespace detail

// Builds a select option list from n names. Names are cut at HA_OPT_LEN bytes
// on a UTF-8 boundary, empty names are skipped, duplicates get " (2)", " (3)".
// At most HA_OPT_MAX options and HA_OPT_BYTES_MAX bytes (each option counted
// with 2 bytes of protobuf framing); the rest are counted in omitted. An empty
// result becomes the single option "None".
inline void buildOptions(OptionList* out, const char* const* names, const uint32_t* refs,
                         size_t n) {
    out->clear();
    size_t bytes = 0;
    bool full = false;
    for (size_t i = 0; i < n; i++) {
        const char* name = names ? names[i] : nullptr;
        if (!name || !*name) continue;
        if (full) {
            out->omitted++;
            continue;
        }
        char cand[HA_OPT_LEN + 1];
        size_t len = esphome::utf8TruncateBytes(name, HA_OPT_LEN);
        memcpy(cand, name, len);
        cand[len] = 0;
        for (int k = 2; detail::optExists(*out, cand) && k < 100; k++) {
            char suffix[8];
            size_t sl = (size_t)(k < 10 ? 4 : 5);  // " (k)"
            suffix[0] = ' ';
            suffix[1] = '(';
            if (k < 10) {
                suffix[2] = (char)('0' + k);
            } else {
                suffix[2] = (char)('0' + k / 10);
                suffix[3] = (char)('0' + k % 10);
            }
            suffix[sl - 1] = ')';
            suffix[sl] = 0;
            char base[HA_OPT_LEN + 1];
            size_t bl = esphome::utf8TruncateBytes(name, HA_OPT_LEN - sl);
            memcpy(base, name, bl);
            base[bl] = 0;
            memcpy(cand, base, bl);
            memcpy(cand + bl, suffix, sl + 1);
        }
        size_t clen = strlen(cand);
        if (out->count >= HA_OPT_MAX || bytes + clen + 2 > HA_OPT_BYTES_MAX) {
            full = true;
            out->omitted++;
            continue;
        }
        memcpy(out->text[out->count], cand, clen + 1);
        out->ref[out->count] = refs ? refs[i] : 0;
        out->src[out->count] = (int16_t)i;
        out->count++;
        bytes += clen + 2;
    }
    if (!out->count) {
        memcpy(out->text[0], "None", 5);
        out->ref[0] = 0;
        out->src[0] = -1;
        out->count = 1;
        out->placeholder = true;
    }
}

// FNV-1 over the option strings (0 separated), the relist change detector.
inline uint32_t optionsHash(const OptionList& l) {
    uint32_t h = 2166136261u;
    for (uint8_t i = 0; i < l.count; i++) {
        for (const char* p = l.text[i];; p++) {
            h *= 16777619u;
            h ^= (uint8_t)*p;
            if (!*p) break;
        }
    }
    return h;
}

// ---------------------------------------------------------------------------
// Media state
// ---------------------------------------------------------------------------

// ESPHome MediaPlayerState values.
enum MediaState : uint8_t {
    MP_NONE = 0,
    MP_IDLE = 1,
    MP_PLAYING = 2,
    MP_PAUSED = 3,
    MP_ANNOUNCING = 4,
    MP_OFF = 5,
    MP_ON = 6,
};

// Sonos transport state as the panel reads it.
enum Transport : uint8_t {
    TR_UNKNOWN = 0,
    TR_PLAYING,
    TR_PAUSED,
    TR_STOPPED,
    TR_NO_MEDIA,
    TR_TRANSITIONING,
};

// Link down gives OFF. PLAYING and PAUSED map directly, STOPPED, NO_MEDIA and
// unknown give IDLE, TRANSITIONING keeps the last steady state.
class MediaTracker {
public:
    MediaTracker() : last_(MP_IDLE) {}
    uint8_t update(bool link_down, uint8_t transport) {
        if (link_down) return MP_OFF;
        switch (transport) {
            case TR_PLAYING: last_ = MP_PLAYING; break;
            case TR_PAUSED: last_ = MP_PAUSED; break;
            case TR_TRANSITIONING: break;
            default: last_ = MP_IDLE; break;
        }
        return last_;
    }

private:
    uint8_t last_;
};

// ESPHome MediaPlayerCommand values.
enum MpCommand : uint32_t {
    MPC_PLAY = 0,
    MPC_PAUSE = 1,
    MPC_STOP = 2,
    MPC_MUTE = 3,
    MPC_UNMUTE = 4,
    MPC_TOGGLE = 5,
    MPC_VOLUME_UP = 6,
    MPC_VOLUME_DOWN = 7,
    MPC_ENQUEUE = 8,
    MPC_REPEAT_ONE = 9,
    MPC_REPEAT_OFF = 10,
    MPC_CLEAR_PLAYLIST = 11,
    MPC_TURN_ON = 12,
    MPC_TURN_OFF = 13,
};

enum Action : uint8_t {
    ACT_NOOP = 0,
    ACT_PLAY,
    ACT_PAUSE,
    ACT_MUTE,
    ACT_UNMUTE,
    ACT_VOLUME_UP,
    ACT_VOLUME_DOWN,
    ACT_REFUSE,
};

// There is no stop on the panel: STOP is a pause. PLAY while playing and PAUSE
// while not playing are no-ops (the state push echoes the real state).
inline uint8_t mediaPlayerAction(uint32_t command, bool playing) {
    switch (command) {
        case MPC_PLAY: return playing ? ACT_NOOP : ACT_PLAY;
        case MPC_PAUSE:
        case MPC_STOP: return playing ? ACT_PAUSE : ACT_NOOP;
        case MPC_TOGGLE: return playing ? ACT_PAUSE : ACT_PLAY;
        case MPC_MUTE: return ACT_MUTE;
        case MPC_UNMUTE: return ACT_UNMUTE;
        case MPC_VOLUME_UP: return ACT_VOLUME_UP;
        case MPC_VOLUME_DOWN: return ACT_VOLUME_DOWN;
        default: return ACT_REFUSE;  // ENQUEUE, REPEAT_*, CLEAR_PLAYLIST, TURN_*, unknown
    }
}

// ---------------------------------------------------------------------------
// Connection state text
// ---------------------------------------------------------------------------

enum LinkReason : uint8_t { LR_OK = 0, LR_NO_SPEAKER, LR_WIFI_DOWN, LR_SPEAKER_SILENT };

struct LinkInputs {
    uint8_t reason;               // LinkReason
    uint32_t error_count;
    uint32_t last_ok_ms;
    uint32_t last_fail_ms;        // 0 = never failed
    bool supervisor_recovering;   // "Wi-Fi reconnecting" or "restart sonos tasks"
};

enum ConnState : uint8_t { CS_OK = 0, CS_SLOW, CS_RECONNECTING, CS_LOST };

inline const char* connectionName(uint8_t s) {
    switch (s) {
        case CS_SLOW: return "Slow";
        case CS_RECONNECTING: return "Reconnecting";
        case CS_LOST: return "Lost";
        default: return "OK";
    }
}

// Age of last_ok_ms is not used: the idle poll cadence leaves long gaps.
inline uint8_t connectionState(const LinkInputs& in) {
    if (in.reason == LR_WIFI_DOWN || in.supervisor_recovering) return CS_RECONNECTING;
    if (in.reason == LR_SPEAKER_SILENT || in.reason == LR_NO_SPEAKER) return CS_LOST;
    bool fail_newer = in.last_fail_ms != 0 && (int32_t)(in.last_fail_ms - in.last_ok_ms) > 0;
    if (in.error_count > 0 || fail_newer) return CS_SLOW;
    return CS_OK;
}

// ---------------------------------------------------------------------------
// Panel guard, stale rule, relist debounce
// ---------------------------------------------------------------------------

// inactive_ms is lv_display_get_inactive_time(): ms since the last touch.
inline bool panelInUse(uint32_t inactive_ms) { return inactive_ms < HA_PANEL_GUARD_MS; }

inline bool isStale(uint32_t recv_ms, uint32_t now_ms) {
    return (uint32_t)(now_ms - recv_ms) > HA_CMD_STALE_MS;
}

// Decides when to close the client so Home Assistant lists the entities again
// after a select option list changed. update() is called about once a second.
class RelistDebounce {
public:
    RelistDebounce() { reset(); }
    void reset() {
        sent_ = 0;
        sent_placeholder_ = false;
        pending_ = false;
        pending_hash_ = 0;
        since_ = 0;
        have_last_ = false;
        last_relist_ = 0;
    }
    // A new session was listed with this combined hash. The 60 s spacing is
    // kept across sessions.
    void setSent(uint32_t hash, bool any_placeholder) {
        sent_ = hash;
        sent_placeholder_ = any_placeholder;
        pending_ = false;
    }
    // True when the client should be closed now.
    bool update(uint32_t current, uint32_t now_ms) {
        if (current == sent_) {
            pending_ = false;
            return false;
        }
        if (!pending_ || current != pending_hash_) {
            pending_ = true;
            pending_hash_ = current;
            since_ = now_ms;
            return false;
        }
        if ((uint32_t)(now_ms - since_) < HA_RELIST_STABLE_MS) return false;
        bool exempt = sent_placeholder_;
        if (!exempt && have_last_ && (uint32_t)(now_ms - last_relist_) < HA_RELIST_SPACING_MS)
            return false;
        have_last_ = true;
        last_relist_ = now_ms;
        pending_ = false;
        return true;
    }

private:
    uint32_t sent_;
    bool sent_placeholder_;
    bool pending_;
    uint32_t pending_hash_;
    uint32_t since_;
    bool have_last_;
    uint32_t last_relist_;
};

}  // namespace ha_ctl

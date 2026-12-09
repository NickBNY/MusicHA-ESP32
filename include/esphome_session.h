#pragma once
/**
 * One ESPHome native API conversation, as a state machine over bytes in and a
 * Sink for bytes out. Framework-free: the same code runs in the firmware HA
 * task (Sink = haSend) and in the host harness (Sink = a socket), and is
 * tested in test/test_esphome_session.
 *
 * Two modes, chosen by begin():
 *   control off  plaintext and read-only. Command messages are counted and
 *                dropped, a Noise client is closed (CLOSE_NOISE).
 *   control on   Noise_NNpsk0 only (esphome_noise.h). A plaintext client gets
 *                one reject frame and is closed. Commands reach the
 *                CommandSink only when secure_ && control_allowed_, where
 *                secure_ is set by the first decrypted transport frame.
 *
 * Handled: Hello, Authentication (no password), Ping, DeviceInfo,
 * ListEntities, SubscribeStates, Disconnect, and (secure control sessions)
 * NumberCommand 51, SelectCommand 54, ButtonCommand 62 and
 * MediaPlayerCommand 65. SwitchCommand 33 is refused and counted. Everything
 * else, including SubscribeLogs (28), SubscribeHomeassistantServices (34) and
 * SubscribeHomeAssistantStates (38), is skipped by length with no reply.
 *
 * Output is never generated faster than the Sink takes it. Replies owed to
 * the peer are kept as flags and counters, the entity list and the initial
 * states as cursors, and bytes are produced into one fixed buffer only when
 * there is room. A Sink that defers (returns 0) leaves the bytes queued for
 * the next flush(). In Noise mode each frame is built plaintext at the end of
 * the buffer, then sealed in place (kSealSpare bytes are kept free for the
 * longer header and the tag). Nothing here allocates.
 */

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "esphome_entities.h"
#include "esphome_noise.h"
#include "esphome_proto.h"
#include "ha_config.h"
#include "ha_control_logic.h"

namespace esphome {

enum MsgType : uint32_t {
    MSG_HELLO_REQ = 1,
    MSG_HELLO_RESP = 2,
    MSG_AUTH_REQ = 3,
    MSG_AUTH_RESP = 4,
    MSG_DISCONNECT_REQ = 5,
    MSG_DISCONNECT_RESP = 6,
    MSG_PING_REQ = 7,
    MSG_PING_RESP = 8,
    MSG_DEVICE_INFO_REQ = 9,
    MSG_DEVICE_INFO_RESP = 10,
    MSG_LIST_ENTITIES_REQ = 11,
    MSG_LIST_BINARY = 12,
    MSG_LIST_SENSOR = 16,
    MSG_LIST_TEXT = 18,
    MSG_LIST_DONE = 19,
    MSG_SUBSCRIBE_STATES = 20,
    MSG_STATE_BINARY = 21,
    MSG_STATE_SENSOR = 25,
    MSG_STATE_TEXT = 27,
    MSG_SUBSCRIBE_LOGS = 28,
    MSG_SWITCH_COMMAND = 33,  // refused: the panel has no switch
    MSG_SUBSCRIBE_HA_SERVICES = 34,
    MSG_SUBSCRIBE_HA_STATES = 38,
    MSG_LIST_NUMBER = 49,
    MSG_STATE_NUMBER = 50,
    MSG_NUMBER_COMMAND = 51,
    MSG_LIST_SELECT = 52,
    MSG_STATE_SELECT = 53,
    MSG_SELECT_COMMAND = 54,
    MSG_LIST_BUTTON = 61,
    MSG_BUTTON_COMMAND = 62,
    MSG_LIST_MEDIA_PLAYER = 63,
    MSG_STATE_MEDIA_PLAYER = 64,
    MSG_MEDIA_PLAYER_COMMAND = 65,
};

static const uint32_t kApiMajor = 1;
static const uint32_t kApiMinor = 10;
static const int kMaxProtocolErrors = 8;
static const uint8_t kMaxOwedPings = 4;

// Spare bytes a Noise frame needs beyond its plaintext form: header 7 instead
// of at least 3, plus the 16-byte tag (4 + 16 = 20, rounded up).
static const size_t kSealSpare = 23;
// Largest payload a Noise frame carries (NoiseResponder::kMaxSealPayload); the
// same limit applies to plaintext frames so both modes drop the same items.
static const size_t kMaxFramePayload = 1024;
// Server reject for a plaintext client of a control-on panel: 0x01, length 19
// (indicator byte 0x01 plus 18 text bytes), 0x01, text. aioesphomeapi reads
// the leading 0x01 and raises RequiresEncryptionAPIError.
static const char kBadIndicator[] = "Bad indicator byte";
static const uint32_t kMaxSelectState = 48;

// Strings must outlive the Session (the firmware keeps them in statics).
struct DeviceIdentity {
    const char* name;              // sonosesp-<mac6>
    const char* friendly_name;     // SonosESP Panel
    const char* mac;               // AA:BB:CC:DD:EE:FF
    const char* esphome_version;   // FIRMWARE_VERSION
    const char* compilation_time;  // __DATE__ " " __TIME__
    const char* model;
    const char* manufacturer;
    const char* project_name;
    const char* project_version;
};

// Output path. fn returns the number of bytes taken (0..len); 0 means
// "deferred, try again later"; a negative value means the link is broken.
struct Sink {
    int (*fn)(void* ctx, const uint8_t* data, size_t len);
    void* ctx;
};

// Where validated commands go. fn returns DROP_NONE when the command was
// queued, else the reason it was not (counted by the session). text is the
// media URL or the room name (NUL terminated) for the kinds that carry one.
struct CommandSink {
    ha_ctl::Drop (*fn)(void* ctx, const ha_ctl::Cmd& cmd, const char* text, size_t text_len);
    void* ctx;
};

// ---------------------------------------------------------------------------
// Message builders. Each writes one complete plaintext frame into out and
// returns its size, or 0 when it does not fit.
// ---------------------------------------------------------------------------

namespace detail {
inline size_t finish(uint8_t* out, size_t cap, uint32_t type, const Writer& w) {
    if (w.overflow() || w.size() > kMaxFramePayload) return 0;
    return frameInPlace(out, cap, type, w.size());
}
inline Writer payloadWriter(uint8_t* out, size_t cap) {
    if (cap < kFrameHeaderMax) return Writer(out, 0);
    return Writer(out + kFrameHeaderMax, cap - kFrameHeaderMax);
}
}  // namespace detail

inline size_t buildEmpty(uint8_t* out, size_t cap, uint32_t type) {
    return writeFrame(out, cap, type, nullptr, 0);
}

inline size_t buildHelloResponse(uint8_t* out, size_t cap, const char* server_info,
                                 const char* name) {
    Writer w = detail::payloadWriter(out, cap);
    w.fieldUint(1, kApiMajor);
    w.fieldUint(2, kApiMinor);
    w.fieldString(3, server_info);
    w.fieldString(4, name);
    return detail::finish(out, cap, MSG_HELLO_RESP, w);
}

// invalid_password = false is the proto3 default, so the payload is empty.
inline size_t buildAuthResponse(uint8_t* out, size_t cap) {
    return buildEmpty(out, cap, MSG_AUTH_RESP);
}

inline size_t buildDeviceInfo(uint8_t* out, size_t cap, const DeviceIdentity& id) {
    Writer w = detail::payloadWriter(out, cap);
    // 1 uses_password = false and 19 api_encryption_supported = false are
    // defaults and therefore omitted.
    w.fieldString(2, id.name);
    w.fieldString(3, id.mac);
    w.fieldString(4, id.esphome_version);
    w.fieldString(5, id.compilation_time);
    w.fieldString(6, id.model);
    w.fieldString(8, id.project_name);
    w.fieldString(9, id.project_version);
    w.fieldString(12, id.manufacturer);
    w.fieldString(13, id.friendly_name);
    return detail::finish(out, cap, MSG_DEVICE_INFO_RESP, w);
}

// ListEntitiesMediaPlayerResponse (63).
inline size_t buildListMediaPlayer(uint8_t* out, size_t cap, int id) {
    if (id < 0 || id >= E_COUNT || kEntities[id].kind != KIND_MEDIA_PLAYER) return 0;
    const EntityDef& e = kEntities[id];
    Writer w = detail::payloadWriter(out, cap);
    w.fieldString(1, e.object_id);
    w.fieldFixed32(2, entityKey(id));
    w.fieldString(3, e.name);
    w.fieldString(5, entityIcon(id));
    w.fieldUint(7, e.category);
    w.fieldBool(8, true);  // supports_pause
    w.fieldUint(11, kMediaFeatureFlags);
    return detail::finish(out, cap, MSG_LIST_MEDIA_PLAYER, w);
}

// ListEntitiesSelectResponse (52). opts null lists the single option "None".
inline size_t buildListSelect(uint8_t* out, size_t cap, int id, const ha_ctl::OptionList* opts) {
    if (id < 0 || id >= E_COUNT || kEntities[id].kind != KIND_SELECT) return 0;
    const EntityDef& e = kEntities[id];
    Writer w = detail::payloadWriter(out, cap);
    w.fieldString(1, e.object_id);
    w.fieldFixed32(2, entityKey(id));
    w.fieldString(3, e.name);
    w.fieldString(5, entityIcon(id));
    if (opts && opts->count) {
        for (uint8_t i = 0; i < opts->count; i++) w.fieldString(6, opts->text[i]);
    } else {
        w.fieldString(6, "None");
    }
    w.fieldUint(8, e.category);
    return detail::finish(out, cap, MSG_LIST_SELECT, w);
}

// ListEntitiesNumberResponse (49): 0..100 step 1, percent, slider.
inline size_t buildListNumber(uint8_t* out, size_t cap, int id) {
    if (id < 0 || id >= E_COUNT || kEntities[id].kind != KIND_NUMBER) return 0;
    const EntityDef& e = kEntities[id];
    Writer w = detail::payloadWriter(out, cap);
    w.fieldString(1, e.object_id);
    w.fieldFixed32(2, entityKey(id));
    w.fieldString(3, e.name);
    w.fieldString(5, entityIcon(id));
    w.fieldFloat(6, 0.0f);
    w.fieldFloat(7, 100.0f);
    w.fieldFloat(8, 1.0f);
    w.fieldUint(10, e.category);
    w.fieldString(11, e.unit);
    w.fieldUint(12, 2);  // NUMBER_MODE_SLIDER
    return detail::finish(out, cap, MSG_LIST_NUMBER, w);
}

// ListEntitiesButtonResponse (61).
inline size_t buildListButton(uint8_t* out, size_t cap, int id) {
    if (id < 0 || id >= E_COUNT || kEntities[id].kind != KIND_BUTTON) return 0;
    const EntityDef& e = kEntities[id];
    Writer w = detail::payloadWriter(out, cap);
    w.fieldString(1, e.object_id);
    w.fieldFixed32(2, entityKey(id));
    w.fieldString(3, e.name);
    w.fieldString(5, entityIcon(id));
    w.fieldUint(7, e.category);
    w.fieldString(8, e.device_class);
    return detail::finish(out, cap, MSG_LIST_BUTTON, w);
}

inline size_t buildListEntity(uint8_t* out, size_t cap, int id,
                              const ha_ctl::OptionList* opts = nullptr) {
    if (id < 0 || id >= E_COUNT) return 0;
    const EntityDef& e = kEntities[id];
    switch (e.kind) {
        case KIND_MEDIA_PLAYER: return buildListMediaPlayer(out, cap, id);
        case KIND_SELECT: return buildListSelect(out, cap, id, opts);
        case KIND_NUMBER: return buildListNumber(out, cap, id);
        case KIND_BUTTON: return buildListButton(out, cap, id);
        default: break;
    }
    Writer w = detail::payloadWriter(out, cap);
    w.fieldString(1, e.object_id);
    w.fieldFixed32(2, entityKey(id));
    w.fieldString(3, e.name);
    uint32_t type = 0;
    switch (e.kind) {
        case KIND_BINARY:
            type = MSG_LIST_BINARY;
            w.fieldString(5, e.device_class);
            w.fieldUint(9, e.category);
            break;
        case KIND_SENSOR:
            type = MSG_LIST_SENSOR;
            w.fieldString(6, e.unit);
            w.fieldInt(7, e.accuracy_decimals);
            w.fieldString(9, e.device_class);
            w.fieldUint(10, e.state_class);
            w.fieldUint(13, e.category);
            break;
        case KIND_TEXT:
            type = MSG_LIST_TEXT;
            w.fieldString(5, entityIcon(id));
            w.fieldUint(7, e.category);
            w.fieldString(8, e.device_class);
            break;
        default: return 0;
    }
    return detail::finish(out, cap, type, w);
}

// MediaPlayerStateResponse (64): state, volume 0..1, muted. No missing flag:
// an unavailable value is sent as the proto3 defaults.
inline size_t buildMediaPlayerState(uint8_t* out, size_t cap, int id, const Value& v) {
    if (id < 0 || id >= E_COUNT || kEntities[id].kind != KIND_MEDIA_PLAYER) return 0;
    Writer w = detail::payloadWriter(out, cap);
    w.fieldFixed32(1, entityKey(id));
    if (!v.missing) {
        w.fieldUint(2, (uint32_t)v.num);
        w.fieldFloat(3, v.num2);
        w.fieldBool(4, v.flag);
    }
    return detail::finish(out, cap, MSG_STATE_MEDIA_PLAYER, w);
}

// SelectStateResponse (53).
inline size_t buildSelectState(uint8_t* out, size_t cap, int id, const Value& v) {
    if (id < 0 || id >= E_COUNT || kEntities[id].kind != KIND_SELECT) return 0;
    Writer w = detail::payloadWriter(out, cap);
    w.fieldFixed32(1, entityKey(id));
    if (!v.missing) w.fieldString(2, v.text, v.text_len);
    w.fieldBool(3, v.missing);
    return detail::finish(out, cap, MSG_STATE_SELECT, w);
}

// NumberStateResponse (50).
inline size_t buildNumberState(uint8_t* out, size_t cap, int id, const Value& v) {
    if (id < 0 || id >= E_COUNT || kEntities[id].kind != KIND_NUMBER) return 0;
    Writer w = detail::payloadWriter(out, cap);
    w.fieldFixed32(1, entityKey(id));
    if (!v.missing) w.fieldFloat(2, v.num);
    w.fieldBool(3, v.missing);
    return detail::finish(out, cap, MSG_STATE_NUMBER, w);
}

inline size_t buildState(uint8_t* out, size_t cap, int id, const Value& v) {
    if (id < 0 || id >= E_COUNT) return 0;
    const EntityDef& e = kEntities[id];
    switch (e.kind) {
        case KIND_MEDIA_PLAYER: return buildMediaPlayerState(out, cap, id, v);
        case KIND_SELECT: return buildSelectState(out, cap, id, v);
        case KIND_NUMBER: return buildNumberState(out, cap, id, v);
        case KIND_BUTTON: return 0;  // buttons have no state
        default: break;
    }
    Writer w = detail::payloadWriter(out, cap);
    w.fieldFixed32(1, entityKey(id));
    uint32_t type = 0;
    switch (e.kind) {
        case KIND_BINARY:
            type = MSG_STATE_BINARY;
            if (!v.missing) w.fieldBool(2, v.flag);
            break;
        case KIND_SENSOR:
            type = MSG_STATE_SENSOR;
            if (!v.missing) w.fieldFloat(2, v.num);
            break;
        case KIND_TEXT:
            type = MSG_STATE_TEXT;
            if (!v.missing) w.fieldString(2, v.text, v.text_len);
            break;
        default: return 0;
    }
    w.fieldBool(3, v.missing);
    return detail::finish(out, cap, type, w);
}

namespace detail {
// Well-formed UTF-8 (no overlongs, surrogates or values above U+10FFFF).
inline bool utf8Valid(const uint8_t* s, size_t n) {
    size_t i = 0;
    while (i < n) {
        uint8_t c = s[i];
        if (c < 0x80) {
            i++;
            continue;
        }
        size_t extra;
        uint32_t cp;
        if (c >= 0xC2 && c <= 0xDF) { extra = 1; cp = c & 0x1F; }
        else if (c >= 0xE0 && c <= 0xEF) { extra = 2; cp = c & 0x0F; }
        else if (c >= 0xF0 && c <= 0xF4) { extra = 3; cp = c & 0x07; }
        else return false;
        if (i + extra >= n) return false;
        for (size_t k = 1; k <= extra; k++) {
            if ((s[i + k] & 0xC0) != 0x80) return false;
            cp = (cp << 6) | (s[i + k] & 0x3F);
        }
        if (extra == 2 && (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF))) return false;
        if (extra == 3 && (cp < 0x10000 || cp > 0x10FFFF)) return false;
        i += extra + 1;
    }
    return true;
}
}  // namespace detail

// ---------------------------------------------------------------------------
// Session
// ---------------------------------------------------------------------------

class Session {
public:
    enum CloseReason : uint8_t {
        CLOSE_NONE = 0,
        CLOSE_PEER_DISCONNECT,  // DisconnectRequest answered
        CLOSE_NOISE,            // client asked for encryption, control is off
        CLOSE_BAD_PREAMBLE,
        CLOSE_BAD_VARINT,
        CLOSE_OVERSIZE,
        CLOSE_PROTOCOL_ERRORS,  // kMaxProtocolErrors in a row
        CLOSE_LINK,             // Sink reported a broken link
        CLOSE_PLAINTEXT_REFUSED,  // control is on and the client sent plaintext
        CLOSE_HANDSHAKE_KEY,    // Noise tag mismatch: wrong key
        CLOSE_HANDSHAKE,        // any other handshake failure
        CLOSE_DECRYPT,          // transport frame failed to decrypt or parse
        CLOSE_NO_KEY,           // control is on but no key was given to begin()
        CLOSE_SEAL,             // a frame could not be sealed
    };

    Session() { begin(false, DeviceIdentity{}); }

    // control_allowed selects Noise mode. psk (32 bytes) and eph_priv (32
    // fresh random bytes) are copied; without psk a control session closes at
    // the first byte (CLOSE_NO_KEY).
    void begin(bool debug, const DeviceIdentity& id, bool control_allowed = false,
               const uint8_t* psk = nullptr, const uint8_t* eph_priv = nullptr,
               bool restart_allowed = false) {
        debug_ = debug;
        id_ = id;
        snprintf(server_info_, sizeof(server_info_), "SonosESP %s",
                 id.esphome_version ? id.esphome_version : "");
        snap_ = nullptr;
        parser_.reset();
        nparser_.reset();
        resp_.reset();
        push_.reset();
        bucket_.reset(0);
        out_len_ = 0;
        now_ = 0;
        hello_done_ = false;
        subscribed_ = false;
        closed_ = false;
        reason_ = CLOSE_NONE;
        errors_ = 0;
        client_major_ = 0;
        owe_hello_ = owe_auth_ = owe_devinfo_ = owe_disconnect_ = false;
        disconnect_queued_ = false;
        pending_close_ = false;
        pending_reason_ = CLOSE_NONE;
        owe_pings_ = 0;
        list_next_ = -1;
        state_next_ = -1;
        control_allowed_ = control_allowed;
        restart_allowed_ = control_allowed && restart_allowed;
        noise_ = control_allowed;
        secure_ = false;
        no_key_ = false;
        if (noise_) {
            if (psk && eph_priv) resp_.begin(psk, eph_priv, id.name, id.mac);
            else no_key_ = true;
        }
        for (int i = 0; i < kSelectCount; i++) {
            opts_[i].clear();
            opt_src_[i] = nullptr;
        }
        captured_ = 0;
        cmd_sink_ = CommandSink{nullptr, nullptr};
        refused_not_secure_ = 0;
        accepted_ = 0;
        total_drops_ = 0;
        last_drop_ = ha_ctl::DROP_NONE;
        memset(drops_, 0, sizeof(drops_));
        fast_active_ = false;
        fast_at_ = 0;
        seal_failures_ = 0;
    }

    // The HA task's own copy of the latest snapshot. May be null (then every
    // state is sent as missing_state).
    void setSnapshot(const HaSnapshot* s) { snap_ = s; }

    // Where validated commands go. Without one every command is dropped as
    // DROP_DISABLED.
    void setCommandSink(const CommandSink& s) { cmd_sink_ = s; }

    // Option lists of the three selects (speaker, favorite, recent). Copied at
    // ListEntities time and used to validate SelectCommand. A null source lists
    // the single option "None".
    void setOptionSources(const ha_ctl::OptionList* speaker, const ha_ctl::OptionList* favorite,
                          const ha_ctl::OptionList* recent) {
        opt_src_[0] = speaker;
        opt_src_[1] = favorite;
        opt_src_[2] = recent;
    }

    // Bytes received from the peer. Returns false when the caller must close.
    bool feed(const uint8_t* data, size_t len, const Sink& sink, uint32_t now_ms = 0) {
        now_ = now_ms;
        for (size_t i = 0; i < len && !closed_ && !owe_disconnect_ && !pending_close_; i++) {
            if (noise_) feedNoiseByte(data[i]);
            else feedPlainByte(data[i]);
        }
        if (!closed_) flush(sink, now_ms);
        return !closed_;
    }

    // Retries queued output and produces more while the Sink takes it.
    bool flush(const Sink& sink, uint32_t now_ms = 0) {
        now_ = now_ms;
        while (!closed_) {
            fill();
            if (!out_len_) break;
            size_t before = out_len_;
            if (!drain(sink)) break;
            if (out_len_ == before) break;  // deferred
            if (out_len_) break;            // partly taken: wait for the next flush
        }
        if (!closed_ && disconnect_queued_ && !out_len_) close(CLOSE_PEER_DISCONNECT);
        if (!closed_ && pending_close_ && !out_len_) close(pending_reason_);
        return !closed_;
    }

    // Queues state messages for entities whose push rule fires, then flushes.
    // Does nothing until the peer subscribed and the initial states are out.
    bool pushStates(const Sink& sink, uint32_t now_ms) {
        now_ = now_ms;
        if (closed_ || !subscribed_ || owe_disconnect_ || pending_close_ || state_next_ >= 0 ||
            !snap_)
            return flush(sink, now_ms);
        Flags f = listFlags();
        for (int id = nextState(0, f); id < E_COUNT; id = nextState(id + 1, f)) {
            Value v = valueFor(id);
            if (!push_.shouldPush(id, v, now_ms)) continue;
            bool ok = append([&](uint8_t* o, size_t c) { return buildState(o, c, id, v); });
            if (!ok) break;  // buffer full: the rest go next tick
            push_.record(id, v, now_ms);
        }
        return flush(sink, now_ms);
    }

    // Milliseconds until the next pushStates(): fast while a command was
    // accepted in the last HA_FAST_WINDOW_MS, else HA_PUSH_MS.
    uint32_t pushIntervalMs(uint32_t now_ms) const {
        if (fast_active_ && (uint32_t)(now_ms - fast_at_) < HA_FAST_WINDOW_MS)
            return HA_FAST_PUSH_MS;
        return HA_PUSH_MS;
    }

    bool closed() const { return closed_; }
    CloseReason closeReason() const { return reason_; }
    bool helloDone() const { return hello_done_; }
    bool subscribed() const { return subscribed_; }
    bool debug() const { return debug_; }
    bool noiseMode() const { return noise_; }
    bool secure() const { return secure_; }
    bool controlAllowed() const { return control_allowed_; }
    uint32_t clientMajor() const { return client_major_; }
    int protocolErrors() const { return errors_; }
    int entityTotal() const { return entityCount(debug_); }
    Flags listFlags() const { return Flags{debug_, secure_ && control_allowed_, restart_allowed_}; }

    // Command accounting.
    uint32_t refusedNotSecure() const { return refused_not_secure_; }
    uint32_t acceptedCommands() const { return accepted_; }
    uint32_t droppedCommands() const { return total_drops_; }
    uint32_t dropCount(uint8_t reason) const {
        return reason < ha_ctl::DROP_COUNT ? drops_[reason] : 0;
    }
    uint8_t lastDrop() const { return last_drop_; }
    uint32_t sealFailures() const { return seal_failures_; }

    // Value as it will be sent. Selects take their text from the option copy.
    Value valueFor(int id) const {
        Value v = {};
        v.missing = true;
        if (!snap_) return v;
        v = valueOf(*snap_, id);
        if (kEntities[id].kind == KIND_SELECT && !v.missing) {
            int s = id - E_SPEAKER_SELECT;
            int idx = (int)v.num;
            if (opts_[s].count == 0 || opts_[s].placeholder || idx < 0 || idx >= opts_[s].count) {
                v.missing = true;
            } else {
                v.text = opts_[s].text[idx];
                v.text_len = strlen(v.text);
            }
        }
        return v;
    }

    // True while bytes are queued or replies are owed: the firmware closes
    // the client when this stays true for HA_DEFER_LIMIT_MS.
    bool hasPendingOutput() const { return out_len_ > 0 || owesReplies(); }
    size_t queuedBytes() const { return out_len_; }

private:
    bool owesReplies() const {
        return owe_hello_ || owe_auth_ || owe_devinfo_ || owe_pings_ || list_next_ >= 0 ||
               state_next_ >= 0 || (owe_disconnect_ && !disconnect_queued_);
    }

    void close(CloseReason r) {
        if (closed_) return;
        closed_ = true;
        reason_ = r;
    }

    // Close once the queued bytes (an error frame) have gone out.
    void closeAfterFlush(CloseReason r) {
        if (pending_close_) return;
        pending_close_ = true;
        pending_reason_ = r;
        owe_hello_ = owe_auth_ = owe_devinfo_ = false;
        owe_pings_ = 0;
        list_next_ = -1;
        state_next_ = -1;
    }

    void protocolError() {
        if (++errors_ >= kMaxProtocolErrors) close(CLOSE_PROTOCOL_ERRORS);
    }

    // -- input ---------------------------------------------------------------

    void feedPlainByte(uint8_t b) {
        FrameParser::Status st = parser_.push(b);
        if (st == FrameParser::NEED_MORE) return;
        if (st == FrameParser::FRAME) {
            handle(parser_.type(), parser_.payload(), parser_.length());
            return;
        }
        close(st == FrameParser::ERR_NOISE          ? CLOSE_NOISE
              : st == FrameParser::ERR_BAD_PREAMBLE ? CLOSE_BAD_PREAMBLE
              : st == FrameParser::ERR_OVERSIZE     ? CLOSE_OVERSIZE
                                                    : CLOSE_BAD_VARINT);
    }

    void feedNoiseByte(uint8_t b) {
        if (no_key_) {
            close(CLOSE_NO_KEY);
            return;
        }
        NoiseFrameParser::Status st = nparser_.push(b);
        if (st == NoiseFrameParser::NEED_MORE) return;
        if (st == NoiseFrameParser::FRAME) {
            onNoiseFrame();
            return;
        }
        if (st == NoiseFrameParser::ERR_PLAINTEXT) {
            queueReject();
            closeAfterFlush(CLOSE_PLAINTEXT_REFUSED);
            return;
        }
        close(st == NoiseFrameParser::ERR_BAD_PREAMBLE ? CLOSE_BAD_PREAMBLE : CLOSE_OVERSIZE);
    }

    void queueReject() {
        const size_t n = sizeof(kBadIndicator) - 1;
        if (out_len_ + 4 + n > sizeof(out_)) return;
        uint8_t* o = out_ + out_len_;
        o[0] = 0x01;
        o[1] = (uint8_t)((1 + n) >> 8);
        o[2] = (uint8_t)(1 + n);
        o[3] = 0x01;
        memcpy(o + 4, kBadIndicator, n);
        out_len_ += 4 + n;
    }

    void onNoiseFrame() {
        if (resp_.phase() == NoiseResponder::P_TRANSPORT) {
            uint16_t type = 0;
            uint8_t* payload = nullptr;
            size_t plen = 0;
            NoiseResponder::Error e = resp_.open(nparser_.body(), nparser_.length(), &type,
                                                 &payload, &plen);
            if (e != NoiseResponder::E_NONE) {
                close(CLOSE_DECRYPT);
                return;
            }
            secure_ = true;
            handle(type, payload, plen);
            return;
        }
        size_t n = 0;
        NoiseResponder::Error e = resp_.step(nparser_.body(), nparser_.length(), out_ + out_len_,
                                             sizeof(out_) - out_len_, &n);
        out_len_ += n;
        if (e == NoiseResponder::E_NONE) return;
        closeAfterFlush(e == NoiseResponder::E_MAC_FAILURE ? CLOSE_HANDSHAKE_KEY
                                                           : CLOSE_HANDSHAKE);
    }

    void handle(uint32_t type, const uint8_t* p, size_t len) {
        switch (type) {
            case MSG_HELLO_REQ: {
                bool malformed = false;
                uint32_t major = 0;
                findVarintField(p, len, 2, &major, &malformed);
                if (malformed) {
                    protocolError();
                    return;
                }
                client_major_ = major > 0xFFFF ? 0xFFFF : major;
                hello_done_ = true;
                owe_hello_ = true;
                errors_ = 0;
                return;
            }
            case MSG_PING_REQ:
                if (owe_pings_ < kMaxOwedPings) owe_pings_++;
                errors_ = 0;
                return;
            case MSG_DISCONNECT_REQ:
                // Answer, drop anything not yet produced, then close. Bytes
                // already queued still go out first.
                owe_disconnect_ = true;
                owe_hello_ = owe_auth_ = owe_devinfo_ = false;
                owe_pings_ = 0;
                list_next_ = -1;
                state_next_ = -1;
                return;
            case MSG_AUTH_REQ:
            case MSG_DEVICE_INFO_REQ:
            case MSG_LIST_ENTITIES_REQ:
            case MSG_SUBSCRIBE_STATES:
                if (!hello_done_) {
                    protocolError();
                    return;
                }
                errors_ = 0;
                if (type == MSG_AUTH_REQ) owe_auth_ = true;
                else if (type == MSG_DEVICE_INFO_REQ) owe_devinfo_ = true;
                else if (type == MSG_LIST_ENTITIES_REQ) {
                    list_next_ = 0;
                    captured_ = 0;
                } else {
                    subscribed_ = true;
                    state_next_ = 0;
                }
                return;
            case MSG_SWITCH_COMMAND:
            case MSG_NUMBER_COMMAND:
            case MSG_SELECT_COMMAND:
            case MSG_BUTTON_COMMAND:
            case MSG_MEDIA_PLAYER_COMMAND:
                handleCommand(type, p, len);
                return;
            default:
                // Unknown or unsupported: skipped by length, no reply.
                return;
        }
    }

    // -- commands ------------------------------------------------------------

    void countDrop(uint8_t reason) {
        if (reason == ha_ctl::DROP_NONE || reason >= ha_ctl::DROP_COUNT) return;
        drops_[reason]++;
        total_drops_++;
        last_drop_ = reason;
    }

    bool playing() const {
        if (!snap_) return false;
        if (snap_->isValid(E_SONOS)) return snap_->media_state == ha_ctl::MP_PLAYING;
        return snap_->playing;
    }

    void dispatch(uint8_t kind, uint8_t slot, int32_t arg, uint32_t key,
                  const char* text = nullptr, size_t text_len = 0) {
        if (!cmd_sink_.fn) {
            countDrop(ha_ctl::DROP_DISABLED);
            return;
        }
        ha_ctl::Cmd c;
        c.kind = kind;
        c.slot = slot;
        c.arg = arg;
        c.key = key;
        c.recv_ms = now_;
        ha_ctl::Drop r = cmd_sink_.fn(cmd_sink_.ctx, c, text, text_len);
        if (r == ha_ctl::DROP_NONE) {
            accepted_++;
            fast_active_ = true;
            fast_at_ = now_;
        } else {
            countDrop(r);
        }
    }

    // Security gate: a command is looked at only for a secure session with
    // control allowed. Everything else is counted and dropped.
    void handleCommand(uint32_t type, const uint8_t* p, size_t len) {
        if (!(secure_ && control_allowed_)) {
            refused_not_secure_++;
            countDrop(ha_ctl::DROP_NOT_SECURE);
            return;
        }
        if (type == MSG_SWITCH_COMMAND) {
            countDrop(ha_ctl::DROP_UNSUPPORTED);
            return;
        }
        if (!bucket_.allow(now_)) {
            countDrop(ha_ctl::DROP_RATE);
            return;
        }
        switch (type) {
            case MSG_NUMBER_COMMAND: onNumber(p, len); break;
            case MSG_SELECT_COMMAND: onSelect(p, len); break;
            case MSG_BUTTON_COMMAND: onButton(p, len); break;
            default: onMediaPlayer(p, len); break;
        }
    }

    // Entity for a command key, only when this session lists it.
    int commandEntity(uint32_t key) const {
        int id = entityForKey(key);
        if (id < 0 || !listed(id, listFlags())) return -1;
        return id;
    }

    void badMessage() {
        countDrop(ha_ctl::DROP_BAD_ARG);
        protocolError();
    }

    void onNumber(const uint8_t* p, size_t len) {
        NumberCommand c;
        if (!decodeNumberCommand(p, len, &c)) return badMessage();
        int id = commandEntity(c.key);
        if (id != E_VOLUME_SET && !(id >= E_ROOM_VOLUME_1 && id <= E_ROOM_VOLUME_8)) {
            countDrop(ha_ctl::DROP_UNSUPPORTED);
            return;
        }
        int v = 0;
        if (id == E_VOLUME_SET) {
            if (!ha_ctl::numberFromFloat(c.state, &v)) {
                countDrop(ha_ctl::DROP_BAD_ARG);
                return;
            }
            dispatch(ha_ctl::CMD_VOLUME, 0, v, c.key);
            return;
        }
        int k = id - E_ROOM_VOLUME_1;
        if (!snap_ || !((snap_->slot_valid >> k) & 1u)) {
            countDrop(ha_ctl::DROP_SLOT_UNUSED);
            return;
        }
        if (!ha_ctl::numberFromFloat(c.state, &v)) {
            countDrop(ha_ctl::DROP_BAD_ARG);
            return;
        }
        dispatch(ha_ctl::CMD_ROOM_VOLUME, (uint8_t)k, v, c.key);
    }

    void onSelect(const uint8_t* p, size_t len) {
        SelectCommand c;
        if (!decodeSelectCommand(p, len, &c)) return badMessage();
        int id = commandEntity(c.key);
        if (id < E_SPEAKER_SELECT || id > E_RECENT_SELECT) {
            countDrop(ha_ctl::DROP_UNSUPPORTED);
            return;
        }
        int s = id - E_SPEAKER_SELECT;
        const ha_ctl::OptionList& l = opts_[s];
        if (c.state_len < 1 || c.state_len > kMaxSelectState || !c.state ||
            !detail::utf8Valid(c.state, c.state_len) || l.placeholder) {
            countDrop(ha_ctl::DROP_UNKNOWN_OPTION);
            return;
        }
        for (uint8_t i = 0; i < l.count; i++) {
            if (strlen(l.text[i]) != c.state_len || memcmp(l.text[i], c.state, c.state_len) != 0)
                continue;
            uint8_t kind = s == 0 ? ha_ctl::CMD_SPEAKER_SELECT
                           : s == 1 ? ha_ctl::CMD_FAVORITE
                                    : ha_ctl::CMD_RECENT;
            dispatch(kind, 0, l.src[i], l.ref[i], l.text[i], c.state_len);
            return;
        }
        countDrop(ha_ctl::DROP_UNKNOWN_OPTION);
    }

    void onButton(const uint8_t* p, size_t len) {
        ButtonCommand c;
        if (!decodeButtonCommand(p, len, &c)) return badMessage();
        switch (commandEntity(c.key)) {
            case E_PLAY:
                if (!playing()) dispatch(ha_ctl::CMD_PLAY, 0, 0, c.key);
                return;
            case E_PAUSE:
                if (playing()) dispatch(ha_ctl::CMD_PAUSE, 0, 0, c.key);
                return;
            case E_NEXT: dispatch(ha_ctl::CMD_NEXT, 0, 0, c.key); return;
            case E_PREVIOUS: dispatch(ha_ctl::CMD_PREVIOUS, 0, 0, c.key); return;
            case E_RESTART: dispatch(ha_ctl::CMD_RESTART, 0, 0, c.key); return;
            default: countDrop(ha_ctl::DROP_UNSUPPORTED); return;
        }
    }

    void onMediaPlayer(const uint8_t* p, size_t len) {
        MediaPlayerCommand c;
        if (!decodeMediaPlayerCommand(p, len, &c)) return badMessage();
        if (commandEntity(c.key) != E_SONOS) {
            countDrop(ha_ctl::DROP_UNSUPPORTED);
            return;
        }
        // No ducking on a Sonos: announcements are refused as a whole.
        if (c.has_announcement && c.announcement) {
            countDrop(ha_ctl::DROP_UNSUPPORTED);
            return;
        }
        if (c.has_media_url) {
            char url[HA_URL_MAX + 1];
            if (!c.media_url || !ha_ctl::validateMediaUrl((const char*)c.media_url,
                                                          c.media_url_len)) {
                countDrop(ha_ctl::DROP_BAD_ARG);
            } else {
                memcpy(url, c.media_url, c.media_url_len);
                url[c.media_url_len] = 0;
                dispatch(ha_ctl::CMD_PLAY_MEDIA, 0, 0, c.key, url, c.media_url_len);
            }
        }
        if (c.has_volume) {
            int v = 0;
            if (!ha_ctl::volumeFromFloat(c.volume, &v)) countDrop(ha_ctl::DROP_BAD_ARG);
            else dispatch(ha_ctl::CMD_VOLUME, 0, v, c.key);
        }
        if (c.has_command) {
            switch (ha_ctl::mediaPlayerAction(c.command, playing())) {
                case ha_ctl::ACT_PLAY: dispatch(ha_ctl::CMD_PLAY, 0, 0, c.key); break;
                case ha_ctl::ACT_PAUSE: dispatch(ha_ctl::CMD_PAUSE, 0, 0, c.key); break;
                case ha_ctl::ACT_MUTE: dispatch(ha_ctl::CMD_MUTE, 0, 1, c.key); break;
                case ha_ctl::ACT_UNMUTE: dispatch(ha_ctl::CMD_MUTE, 0, 0, c.key); break;
                case ha_ctl::ACT_VOLUME_UP: dispatch(ha_ctl::CMD_VOLUME_UP, 0, 0, c.key); break;
                case ha_ctl::ACT_VOLUME_DOWN:
                    dispatch(ha_ctl::CMD_VOLUME_DOWN, 0, 0, c.key);
                    break;
                case ha_ctl::ACT_REFUSE: countDrop(ha_ctl::DROP_UNSUPPORTED); break;
                default: break;  // no-op
            }
        }
    }

    // -- output --------------------------------------------------------------

    // Appends one frame built by fn; false when it does not fit. In Noise mode
    // fn builds the plaintext form with kSealSpare bytes held back, then the
    // frame is sealed in place.
    template <typename F>
    bool append(F fn) {
        size_t room = sizeof(out_) - out_len_;
        if (!noise_) {
            size_t sz = fn(out_ + out_len_, room);
            if (!sz) return false;
            out_len_ += sz;
            return true;
        }
        if (room <= kSealSpare) return false;
        size_t sz = fn(out_ + out_len_, room - kSealSpare);
        if (!sz) return false;
        return sealPlain(out_ + out_len_, room, sz);
    }

    // buf holds a plaintext frame (0x00, len, type, payload) of `plain` bytes.
    bool sealPlain(uint8_t* buf, size_t room, size_t plain) {
        uint32_t plen = 0, type = 0;
        size_t a = plain > 1 ? readVarint(buf + 1, plain - 1, &plen) : 0;
        size_t b = a ? readVarint(buf + 1 + a, plain - 1 - a, &type) : 0;
        if (buf[0] != 0x00 || !a || !b) {
            seal_failures_++;
            return false;
        }
        size_t hdr = 1 + a + b;
        memmove(buf + kSealHeader, buf + hdr, plen);
        size_t r = resp_.seal(buf, room, (uint16_t)type, plen);
        if (!r) {
            seal_failures_++;
            close(CLOSE_SEAL);
            return false;
        }
        out_len_ += r;
        return true;
    }

    static int nextState(int from, const Flags& f) {
        for (int id = from < 0 ? 0 : from; id < E_COUNT; id++)
            if (listed(id, f) && hasState(id)) return id;
        return E_COUNT;
    }

    void captureOptions(int s) {
        if (captured_ & (1u << s)) return;
        if (opt_src_[s]) opts_[s] = *opt_src_[s];
        else ha_ctl::buildOptions(&opts_[s], nullptr, nullptr, 0);
        captured_ |= (uint8_t)(1u << s);
    }

    // Produces owed output into the buffer while it fits. An item too large
    // even for an empty buffer is dropped so it cannot stall the session.
    void fill() {
        if (pending_close_) return;
        for (;;) {
            bool ok = false;
            if (owe_hello_) {
                ok = append([&](uint8_t* o, size_t c) {
                    return buildHelloResponse(o, c, server_info_, id_.name);
                });
                if (ok || !out_len_) owe_hello_ = false;
            } else if (owe_auth_) {
                ok = append([](uint8_t* o, size_t c) { return buildAuthResponse(o, c); });
                if (ok || !out_len_) owe_auth_ = false;
            } else if (owe_pings_) {
                ok = append([](uint8_t* o, size_t c) { return buildEmpty(o, c, MSG_PING_RESP); });
                if (ok || !out_len_) owe_pings_--;
            } else if (owe_devinfo_) {
                ok = append([&](uint8_t* o, size_t c) { return buildDeviceInfo(o, c, id_); });
                if (ok || !out_len_) owe_devinfo_ = false;
            } else if (list_next_ >= 0) {
                Flags f = listFlags();
                int id = nextListed(list_next_, f);
                if (id < E_COUNT) {
                    int sel = (kEntities[id].kind == KIND_SELECT) ? id - E_SPEAKER_SELECT : -1;
                    if (sel >= 0) captureOptions(sel);
                    list_next_ = id;
                    ok = append([&](uint8_t* o, size_t c) {
                        return buildListEntity(o, c, id, sel >= 0 ? &opts_[sel] : nullptr);
                    });
                    if (ok || !out_len_) list_next_ = id + 1;
                } else {
                    ok = append([](uint8_t* o, size_t c) { return buildEmpty(o, c, MSG_LIST_DONE); });
                    if (ok || !out_len_) list_next_ = -1;
                }
            } else if (state_next_ >= 0) {
                Flags f = listFlags();
                int id = nextState(state_next_, f);
                if (id >= E_COUNT) {
                    state_next_ = -1;
                    continue;
                }
                Value v = {};
                v.missing = true;
                if (snap_) v = valueFor(id);
                state_next_ = id;
                ok = append([&](uint8_t* o, size_t c) { return buildState(o, c, id, v); });
                if (ok) push_.record(id, v, now_);
                if (ok || !out_len_) state_next_ = id + 1;
            } else if (owe_disconnect_ && !disconnect_queued_) {
                ok = append([](uint8_t* o, size_t c) {
                    return buildEmpty(o, c, MSG_DISCONNECT_RESP);
                });
                // Always the last frame; flush() closes once it is out.
                if (ok) disconnect_queued_ = true;
                return;
            } else {
                return;
            }
            if (!ok || closed_) return;
        }
    }

    // Sends queued bytes in chunks. False when the link broke.
    bool drain(const Sink& sink) {
        while (out_len_) {
            size_t chunk = out_len_ < HA_TX_CHUNK_BYTES ? out_len_ : HA_TX_CHUNK_BYTES;
            int r = sink.fn ? sink.fn(sink.ctx, out_, chunk) : -1;
            if (r < 0) {
                close(CLOSE_LINK);
                return false;
            }
            if (r == 0) return true;
            size_t taken = (size_t)r > chunk ? chunk : (size_t)r;
            memmove(out_, out_ + taken, out_len_ - taken);
            out_len_ -= taken;
            if (taken < chunk) return true;
        }
        return true;
    }

    bool debug_;
    DeviceIdentity id_;
    char server_info_[48];
    const HaSnapshot* snap_;
    FrameParser parser_;
    NoiseFrameParser nparser_;
    NoiseResponder resp_;
    PushState push_;
    ha_ctl::TokenBucket bucket_;
    uint8_t out_[HA_TX_BUF_BYTES];
    size_t out_len_;
    uint32_t now_;
    bool hello_done_;
    bool subscribed_;
    bool closed_;
    CloseReason reason_;
    int errors_;
    uint32_t client_major_;
    bool owe_hello_, owe_auth_, owe_devinfo_, owe_disconnect_;
    bool disconnect_queued_;
    bool pending_close_;
    CloseReason pending_reason_;
    uint8_t owe_pings_;
    int list_next_;
    int state_next_;
    // control
    bool control_allowed_;
    bool restart_allowed_;
    bool noise_;
    bool secure_;
    bool no_key_;
    CommandSink cmd_sink_;
    ha_ctl::OptionList opts_[kSelectCount] = {};
    const ha_ctl::OptionList* opt_src_[kSelectCount];
    uint8_t captured_;
    uint32_t refused_not_secure_;
    uint32_t accepted_;
    uint32_t total_drops_;
    uint8_t last_drop_;
    uint32_t drops_[ha_ctl::DROP_COUNT];
    bool fast_active_;
    uint32_t fast_at_;
    uint32_t seal_failures_;
};

}  // namespace esphome

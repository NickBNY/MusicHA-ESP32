#!/usr/bin/env python3
"""Drive tools/esphome_host/host_server.cpp with the real aioesphomeapi client
and python-zeroconf.

  check_client.py api  --port P [--debug] --version V [--hold S]
  check_client.py mdns --udp-port P --tcp-port P

  check_client.py control --port P --psk B64 --version V --log FILE [--hold S]
  check_client.py reject  --port P --psk B64 --wrong-psk B64 --log FILE
Expected object_ids, keys, names and attributes below are an independent copy
of design.md ("Entities and keys"), so a typo in the C++ table is caught.
Exit code 0 only when every assertion holds.
"""
import argparse
import asyncio
import socket
import sys
import time

from aioesphomeapi import (
    APIClient,
    BinarySensorInfo,
    BinarySensorState,
    ButtonInfo,
    EntityCategory,
    InvalidEncryptionKeyAPIError,
    MediaPlayerCommand,
    MediaPlayerEntityState,
    MediaPlayerInfo,
    MediaPlayerState,
    NumberInfo,
    RequiresEncryptionAPIError,
    SelectInfo,
    SensorInfo,
    SensorState,
    SensorStateClass,
    TextSensorInfo,
    TextSensorState,
)

DIAG = EntityCategory.DIAGNOSTIC
CONF = EntityCategory.CONFIG
NONE = EntityCategory.NONE

T, B, S = "text", "binary", "sensor"
M, TI, NO = SensorStateClass.MEASUREMENT, SensorStateClass.TOTAL_INCREASING, SensorStateClass.NONE

# object_id, key, kind, name, unit, device_class, state_class, category
BASIC = [
    ("now_playing", 0xF1142A44, T, "Now playing", "", "", None, NONE),
    ("playing", 0x6E6F9C21, B, "Playing", "", "running", None, NONE),
    ("speaker", 0xA3DA01BC, T, "Current speaker", "", "", None, NONE),
    ("volume", 0x8FFEBE43, S, "Volume level", "%", "", M, NONE),
    ("wifi_rssi", 0x3800D7CC, S, "WiFi signal", "dBm", "signal_strength", M, DIAG),
    ("uptime", 0x4EEE9F69, S, "Uptime", "s", "duration", TI, DIAG),
    # Control release: read-only, listed in every mode.
    ("source", 0x8439099E, T, "Source", "", "", None, NONE),
    ("connection_state", 0x23D4C08F, T, "Connection state", "", "", None, DIAG),
]
DEBUG = [
    ("heap_free", 0x86134E68, S, "Heap free", "kB", "", M, DIAG),
    ("heap_min", 0x96739752, S, "Heap minimum", "kB", "", M, DIAG),
    ("heap_largest", 0xB038BE4E, S, "Heap largest block", "kB", "", M, DIAG),
    ("dma_free", 0x1359363A, S, "DMA free", "kB", "", M, DIAG),
    ("psram_free", 0x18DB5D77, S, "PSRAM free", "kB", "", M, DIAG),
    ("stack_main", 0x894B77F1, S, "Stack main", "B", "", M, DIAG),
    ("stack_art", 0x076647AD, S, "Stack art", "B", "", M, DIAG),
    ("stack_net", 0x0855003F, S, "Stack network", "B", "", M, DIAG),
    ("stack_poll", 0xBFEB5CC1, S, "Stack poll", "B", "", M, DIAG),
    ("stack_clkbg", 0xE98B50BF, S, "Stack clock photo", "B", "", M, DIAG),
    ("stack_lyrics", 0x018BC57A, S, "Stack lyrics", "B", "", M, DIAG),
    ("reset_reason", 0xB08FB6BD, T, "Reset reason", "", "", None, DIAG),
    ("reboot_history", 0x4A8ECB93, T, "Reboot history", "", "", None, DIAG),
    ("unexpected_reboots", 0x609749A3, S, "Unexpected reboots", "", "", M, DIAG),
    ("wifi_reconnects", 0x4DB38DFF, S, "WiFi reconnects", "", "", TI, DIAG),
    ("discovery_runs", 0x35904D76, S, "Discovery runs", "", "", TI, DIAG),
    ("art_dma_aborts", 0x7C3DE15B, S, "Art DMA aborts", "", "", TI, DIAG),
    ("dma_recoveries", 0xE3632BE5, S, "DMA recoveries", "", "", TI, DIAG),
    ("ha_shed_events", 0xDAB3288F, S, "HA shed events", "", "", TI, DIAG),
    ("ha_tx_deferrals", 0x2A82613A, S, "HA send deferrals", "", "", TI, DIAG),
    ("speaker_count", 0x084E8318, S, "Speaker count", "", "", M, DIAG),
    ("sync_refresh_age", 0x777E5F70, S, "Speaker refresh age", "s", "duration", M, DIAG),
    ("sync_daily_age", 0xDF43F5C6, S, "Daily check age", "s", "duration", M, DIAG),
    ("coredump_present", 0x006F984A, B, "Core dump present", "", "problem", None, DIAG),
    ("supervisor_state", 0xE4D6EA5D, T, "Network supervisor", "", "", None, DIAG),
    ("supervisor_actions", 0xD9E01E23, S, "Supervisor repairs", "", "", TI, DIAG),
    ("flushes_per_min", 0x4AA20A80, S, "Display flushes per minute", "", "", M, DIAG),
    ("soap_per_min", 0x509FE4A1, S, "Sonos requests per minute", "", "", M, DIAG),
    ("dma_min", 0x596AA874, S, "DMA minimum", "kB", "", M, DIAG),
    ("psram_min", 0xC397E90B, S, "PSRAM minimum", "kB", "", M, DIAG),
    ("ha_cmd_dropped", 0x3B0072DA, S, "HA commands dropped", "", "", TI, DIAG),
    ("ha_cmd_last_drop", 0xC2DB40D4, T, "HA last drop reason", "", "", None, DIAG),
]
# Control entities, listed only for a Noise session with control on. Keys are
# the FNV-1 values in design.md; room slots are fixed, named by position.
CONTROL_SIMPLE = [
    ("sonos", 0x26667275, "Sonos", NONE, "mdi:speaker-wireless"),
    ("speaker_select", 0x40276E33, "Speaker", NONE, "mdi:speaker-multiple"),
    ("favorite_select", 0xBF83DDB8, "Favorite", NONE, "mdi:star"),
    ("recent_select", 0xA45EF4EB, "Recent", NONE, "mdi:history"),
    ("volume_set", 0xDBFAFDD6, "Volume", NONE, "mdi:volume-high"),
]
ROOM_VOLUME_KEYS = [0xF357A1A1 + i for i in range(8)]
ROOM_NAME_KEYS = [0x50E96DEA, 0x50E96DE9, 0x50E96DE8, 0x50E96DEF,
                  0x50E96DEE, 0x50E96DED, 0x50E96DEC, 0x50E96DE3]
BUTTONS = [
    ("play", 0x4AE0223F, "Play", NONE, "mdi:play"),
    ("pause", 0xB85523E5, "Pause", NONE, "mdi:pause"),
    ("next", 0x3A94474A, "Next", NONE, "mdi:skip-next"),
    ("previous", 0xFAF9BBF6, "Previous", NONE, "mdi:skip-previous"),
]
RESTART = ("restart", 0x47BA7052, "Restart panel", CONF, "")
SPEAKERS = ["Living Room", "Kitchen", "Bedroom", "Office"]
FAVORITES = ["Jazz Radio", "Morning News", "Chill Mix"]
RECENTS = ["Evening Playlist", "Podcast Daily"]
K_SONOS, K_SPEAKER_SEL, K_FAV_SEL, K_REC_SEL, K_VOLUME = (
    0x26667275, 0x40276E33, 0xBF83DDB8, 0xA45EF4EB, 0xDBFAFDD6)
K_PLAY, K_PAUSE, K_NEXT, K_PREV, K_RESTART = (
    0x4AE0223F, 0xB85523E5, 0x3A94474A, 0xFAF9BBF6, 0x47BA7052)

INFO_TYPE = {T: TextSensorInfo, B: BinarySensorInfo, S: SensorInfo}
STATE_TYPE = {T: TextSensorState, B: BinarySensorState, S: SensorState}
NAME = "sonosesp-123456"  # last 3 MAC bytes of the harness MAC 24:EC:4A:12:34:56
MAC = "24:EC:4A:12:34:56"

failures = []


def check(cond, msg):
    if cond:
        print(f"  ok   {msg}")
    else:
        print(f"  FAIL {msg}")
        failures.append(msg)


async def wait_for(pred, timeout):
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        if pred():
            return True
        await asyncio.sleep(0.1)
    return pred()


async def run_api(args):
    expected = BASIC + (DEBUG if args.debug else [])
    mode = "debug" if args.debug else "no-debug"
    print(f"[api/{mode}] connecting to 127.0.0.1:{args.port}")
    client = APIClient("127.0.0.1", args.port, None, noise_psk=None, expected_name=NAME)
    lost = []

    async def on_stop(expected_disconnect):
        lost.append(expected_disconnect)

    await asyncio.wait_for(client.connect(on_stop=on_stop, login=True), 10)
    check(True, "connect + hello + authentication (no password, no noise_psk)")

    info = await asyncio.wait_for(client.device_info(), 10)
    check(info.name == NAME, f"device_info.name == {NAME} (got {info.name!r})")
    check(info.mac_address == MAC, f"mac_address == {MAC} (got {info.mac_address!r})")
    check(
        info.esphome_version == args.version,
        f"esphome_version == FIRMWARE_VERSION {args.version} (got {info.esphome_version!r})",
    )
    check(info.model == "JC4880P443C 4in (ESP32-P4 v1.3)", f"model (got {info.model!r})")
    check(info.manufacturer == "SonosESP", f"manufacturer (got {info.manufacturer!r})")
    check(info.project_name == "OpenSurface.SonosESP", f"project_name (got {info.project_name!r})")
    check(info.project_version == args.version, f"project_version (got {info.project_version!r})")
    check(info.friendly_name == "SonosESP Panel", f"friendly_name (got {info.friendly_name!r})")
    check(not info.uses_password, "uses_password is false")
    check(bool(info.compilation_time), f"compilation_time present ({info.compilation_time!r})")
    check(
        not getattr(info, "api_encryption_supported", False),
        "api_encryption_supported is false",
    )

    entities, services = await asyncio.wait_for(client.list_entities_services(), 10)
    want = len(expected)
    check(len(entities) == want, f"{want} entities listed (got {len(entities)})")
    check(not services, "no services listed")
    keys = [e.key for e in entities]
    check(len(set(keys)) == len(keys), "entity keys are unique")
    by_id = {e.object_id: e for e in entities}
    for oid, key, kind, name, unit, dclass, sclass, cat in expected:
        e = by_id.get(oid)
        if e is None:
            check(False, f"entity {oid} listed")
            continue
        problems = []
        if not isinstance(e, INFO_TYPE[kind]):
            problems.append(f"type {type(e).__name__}")
        if e.key != key:
            problems.append(f"key 0x{e.key:08X} != 0x{key:08X}")
        if e.name != name:
            problems.append(f"name {e.name!r} != {name!r}")
        if e.entity_category != cat:
            problems.append(f"category {e.entity_category} != {cat}")
        if kind in (S, B) and e.device_class != dclass:
            problems.append(f"device_class {e.device_class!r} != {dclass!r}")
        if kind == S:
            if e.unit_of_measurement != unit:
                problems.append(f"unit {e.unit_of_measurement!r} != {unit!r}")
            if e.state_class != sclass:
                problems.append(f"state_class {e.state_class} != {sclass}")
            if e.accuracy_decimals != 0:
                problems.append(f"accuracy {e.accuracy_decimals}")
        check(not problems, f"entity {oid}" + (": " + "; ".join(problems) if problems else ""))
    if not args.debug:
        check(
            not any(e.object_id == "heap_free" for e in entities),
            "debug entities absent without --debug",
        )

    states = {}
    history = {}

    def on_state(s):
        states[s.key] = s
        history.setdefault(s.key, []).append(s)

    client.subscribe_states(on_state)
    got_all = await wait_for(lambda: len(states) >= want, 5)
    check(got_all, f"initial states for all {want} entities within 5 s (got {len(states)})")
    for oid, key, kind, *_ in expected:
        s = states.get(key)
        if s is None:
            continue
        if not isinstance(s, STATE_TYPE[kind]):
            check(False, f"state type for {oid}: {type(s).__name__}")
    np = states.get(0xF1142A44)
    check(
        isinstance(np, TextSensorState) and np.state.startswith("Beyonc\u00e9 - Track "),
        f"now_playing text round-trips UTF-8 (got {getattr(np, 'state', None)!r})",
    )
    spk = states.get(0xA3DA01BC)
    check(getattr(spk, "state", None) == "Living Room", f"speaker == Living Room (got {getattr(spk, 'state', None)!r})")
    vol = states.get(0x8FFEBE43)
    check(isinstance(vol, SensorState) and not vol.missing_state, "volume has a value")
    if args.debug:
        daily = states.get(0xDF43F5C6)
        check(
            isinstance(daily, SensorState) and daily.missing_state,
            "sync_daily_age arrives as missing_state",
        )
        stack = states.get(0x894B77F1)
        check(isinstance(stack, SensorState) and stack.state == 1000.0, f"stack_main == 1000 (got {getattr(stack, 'state', None)})")
        hist = states.get(0x4A8ECB93)
        check(
            isinstance(hist, TextSensorState) and hist.state == "power on 12s; software 3600s",
            "reboot_history text",
        )
        heap = states.get(0x86134E68)
        check(
            isinstance(heap, SensorState) and 195 <= heap.state <= 207,
            f"heap_free reported in kB (got {getattr(heap, 'state', None)})",
        )

    if args.quiet:
        await _quiet_checks(client, lost, args)
        return
    first_vol = len(history.get(0x8FFEBE43, []))
    first_np = len(history.get(0xF1142A44, []))
    updated = await wait_for(
        lambda: len(history.get(0x8FFEBE43, [])) > first_vol
        and len(history.get(0xF1142A44, [])) > first_np,
        8,
    )
    check(updated, "state updates arrive after the initial states (volume and now_playing)")
    if len(history.get(0xF1142A44, [])) > first_np:
        newest = history[0xF1142A44][-1].state
        check(newest != history[0xF1142A44][0].state, f"now_playing changed to {newest!r}")

    hold = args.hold
    print(f"[api/{mode}] holding the connection for {hold} s (keepalive is 20 s)")
    await asyncio.sleep(hold)
    check(not lost, "still connected after the hold (no on_stop)")
    check(len(history.get(0x4EEE9F69, [])) >= 1, "uptime state present")

    await asyncio.wait_for(client.disconnect(), 10)
    check(True, "clean disconnect")
    await asyncio.sleep(0.3)


async def _quiet_checks(client, lost, args):
    """Idle connection: the real client keepalive Ping fires and is answered."""
    print(f"[api/quiet] idle for {args.hold} s, no server pushes; the client pings after about 2 keepalive intervals (40 s)")
    await asyncio.sleep(args.hold)
    check(not lost, "still connected after the keepalive interval (no on_stop)")
    await asyncio.wait_for(client.disconnect(), 10)
    check(True, "clean disconnect")
    await asyncio.sleep(0.5)
    await _raw_ping(args.port)


async def _raw_ping(port):
    """Wire-level proof the Ping is answered: Hello then Ping over a raw socket."""
    print("[api/quiet] raw socket: Hello, then Ping, expect HelloResponse then PingResponse")
    reader, writer = await asyncio.open_connection("127.0.0.1", port)
    hello = bytes([0x0A, 0x04]) + b"test" + bytes([0x10, 0x01])  # client_info, api_version_major=1
    writer.write(bytes([0x00, len(hello), 0x01]) + hello)
    writer.write(bytes([0x00, 0x00, 0x07]))
    await writer.drain()
    data = b""
    try:
        while not data.endswith(bytes([0x00, 0x00, 0x08])):
            chunk = await asyncio.wait_for(reader.read(512), 3)
            if not chunk:
                break
            data += chunk
    except asyncio.TimeoutError:
        pass
    check(data.startswith(bytes([0x00]) ) and data[2:3] == bytes([0x02]), "HelloResponse (type 2) first")
    check(data.endswith(bytes([0x00, 0x00, 0x08])), "PingResponse (00 00 08) received")
    writer.close()
    await writer.wait_closed()


def run_mdns(args):
    from zeroconf import (
        DNSAddress,
        DNSIncoming,
        DNSOutgoing,
        DNSPointer,
        DNSQuestion,
        DNSService,
        DNSText,
    )
    from zeroconf import const

    def ask(name, qtype, timeout):
        out = DNSOutgoing(const._FLAGS_QR_QUERY)
        out.add_question(DNSQuestion(name, qtype, const._CLASS_IN))
        sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        sock.settimeout(timeout)
        try:
            for pkt in out.packets():
                sock.sendto(pkt, ("127.0.0.1", args.udp_port))
            data, _ = sock.recvfrom(2000)
        except socket.timeout:
            return None
        finally:
            sock.close()
        return DNSIncoming(data)

    print(f"[mdns] query PTR _esphomelib._tcp.local to 127.0.0.1:{args.udp_port}")
    msg = ask("_esphomelib._tcp.local.", const._TYPE_PTR, 3)
    check(msg is not None, "reply received")
    if msg is None:
        return
    check(msg.is_response(), "reply has the response flag")
    recs = msg.answers()
    ptr = [r for r in recs if isinstance(r, DNSPointer)]
    srv = [r for r in recs if isinstance(r, DNSService)]
    txt = [r for r in recs if isinstance(r, DNSText)]
    adr = [r for r in recs if isinstance(r, DNSAddress)]
    inst = f"{NAME}._esphomelib._tcp.local."
    check(len(ptr) == 1 and ptr[0].name == "_esphomelib._tcp.local." and ptr[0].alias == inst, f"PTR -> {inst}")
    check(len(srv) == 1 and srv[0].port == args.tcp_port, f"SRV port == {args.tcp_port}")
    check(len(srv) == 1 and srv[0].server == f"{NAME}.local.", f"SRV target {NAME}.local.")
    mac_hex = MAC.replace(":", "").lower()
    props = {}
    if txt:
        raw = txt[0].text
        i = 0
        while i < len(raw):
            ln = raw[i]
            item = raw[i + 1 : i + 1 + ln].decode()
            k, _, v = item.partition("=")
            props[k] = v
            i += 1 + ln
    check(props.get("mac") == mac_hex and len(mac_hex) == 12, f"TXT mac={mac_hex} (got {props})")
    check(
        len(adr) == 1 and adr[0].address == bytes([127, 0, 0, 1]) and adr[0].name == f"{NAME}.local.",
        "A record for the instance host",
    )

    print("[mdns] query A for the instance host")
    msg = ask(f"{NAME}.local.", const._TYPE_A, 3)
    check(
        msg is not None and any(isinstance(r, DNSAddress) for r in msg.answers()),
        "A query answered",
    )

    print("[mdns] query for another host gets no reply")
    msg = ask("somebody-else.local.", const._TYPE_A, 0.6)
    check(msg is None, "no reply for a name that is not ours")


# ---------------------------------------------------------------------------
# control (Noise) scenarios
# ---------------------------------------------------------------------------
def fake_log(path):
    """Lines the FakeSonos and the harness wrote to the server's stderr so far."""
    with open(path, encoding="utf-8", errors="replace") as fh:
        return [ln.rstrip("\n") for ln in fh]
def fake_cmds(path):
    return [ln[len("[fake] "):] for ln in fake_log(path) if ln.startswith("[fake] ")]
def last_drops(path):
    """Counts of the last '[harness] drops total=N reason=n ...' line."""
    out = {}
    for ln in fake_log(path):
        if ln.startswith("[harness] drops "):
            out = {}
            for part in ln.split()[2:]:
                k, _, v = part.partition("=")
                out[k] = int(v)
    return out
def check_entity_common(e, key, name, cat, icon, problems):
    if e.key != key:
        problems.append(f"key 0x{e.key:08X} != 0x{key:08X}")
    if e.name != name:
        problems.append(f"name {e.name!r} != {name!r}")
    if e.entity_category != cat:
        problems.append(f"category {e.entity_category} != {cat}")
    if icon and e.icon != icon:
        problems.append(f"icon {e.icon!r} != {icon!r}")
def check_listing(entities, want_restart):
    # 6 first-release entities + 27 control entities (28 with the Restart button);
    # source and connection_state are in BASIC and in the 28.
    want = 6 + 27 + (1 if want_restart else 0)
    check(len(entities) == want, f"{want} entities listed (got {len(entities)})")
    keys = [e.key for e in entities]
    check(len(set(keys)) == len(keys), "entity keys are unique")
    by_id = {e.object_id: e for e in entities}
    for oid, key, kind, name, unit, dclass, sclass, cat in BASIC:
        e = by_id.get(oid)
        check(e is not None and e.key == key and e.name == name,
              f"basic entity {oid} listed with key and name")
    for oid, key, name, cat, icon in CONTROL_SIMPLE:
        e = by_id.get(oid)
        if e is None:
            check(False, f"control entity {oid} listed")
            continue
        problems = []
        check_entity_common(e, key, name, cat, icon, problems)
        if oid == "sonos":
            if not isinstance(e, MediaPlayerInfo):
                problems.append(f"type {type(e).__name__}")
            else:
                if e.feature_flags != 22029:
                    problems.append(f"feature_flags {e.feature_flags} != 22029")
                if not e.supports_pause:
                    problems.append("supports_pause false")
        elif oid.endswith("_select"):
            if not isinstance(e, SelectInfo):
                problems.append(f"type {type(e).__name__}")
            else:
                exp = {"speaker_select": SPEAKERS, "favorite_select": FAVORITES,
                       "recent_select": RECENTS}[oid]
                if list(e.options) != exp:
                    problems.append(f"options {list(e.options)} != {exp}")
        else:
            if not isinstance(e, NumberInfo):
                problems.append(f"type {type(e).__name__}")
            else:
                got = (e.min_value, e.max_value, e.step, e.unit_of_measurement)
                if got != (0.0, 100.0, 1.0, "%"):
                    problems.append(f"range/unit {got}")
        check(not problems, f"control entity {oid}" + (": " + "; ".join(problems) if problems else ""))
    for k in range(8):
        e = by_id.get(f"room_volume_{k+1}")
        ok = (isinstance(e, NumberInfo) and e.key == ROOM_VOLUME_KEYS[k]
              and e.name == f"Room volume {k+1}" and e.unit_of_measurement == "%")
        check(ok, f"fixed room slot number room_volume_{k+1}")
        e = by_id.get(f"room_name_{k+1}")
        ok = (isinstance(e, TextSensorInfo) and e.key == ROOM_NAME_KEYS[k]
              and e.name == f"Room {k+1}" and e.entity_category == DIAG)
        check(ok, f"fixed room slot text sensor room_name_{k+1}")
    for oid, key, name, cat, icon in BUTTONS + ([RESTART] if want_restart else []):
        e = by_id.get(oid)
        problems = []
        if not isinstance(e, ButtonInfo):
            problems.append("missing or wrong type")
        else:
            check_entity_common(e, key, name, cat, icon, problems)
        check(not problems, f"button {oid}" + (": " + "; ".join(problems) if problems else ""))
    if not want_restart:
        check("restart" not in by_id, "Restart button is not listed without the opt-in")
async def run_control(args):
    print(f"[control] connecting to 127.0.0.1:{args.port} with the Noise key")
    client = APIClient("127.0.0.1", args.port, None, noise_psk=args.psk, expected_name=NAME)
    lost = []
    async def on_stop(expected_disconnect):
        lost.append(expected_disconnect)
    await asyncio.wait_for(client.connect(on_stop=on_stop, login=True), 10)
    check(True, "Noise handshake with the right key, connect + hello")
    info = await asyncio.wait_for(client.device_info(), 10)
    check(info.name == NAME, f"device_info.name == {NAME} (got {info.name!r})")
    check(info.mac_address == MAC, f"mac_address == {MAC}")
    check(info.esphome_version == args.version, f"esphome_version == {args.version}")
    entities, services = await asyncio.wait_for(client.list_entities_services(), 10)
    check_listing(entities, True)
    states = {}
    stamp = {}
    def on_state(s):
        states[s.key] = s
        stamp[s.key] = time.monotonic()
    client.subscribe_states(on_state)
    check(await wait_for(lambda: len(states) >= len(entities) - 5, 5), "initial states arrive")
    mp = states.get(K_SONOS)
    check(isinstance(mp, MediaPlayerEntityState) and mp.state == MediaPlayerState.PAUSED,
          f"media_player starts PAUSED (got {getattr(mp, 'state', None)})")
    check(getattr(states.get(K_SPEAKER_SEL), "state", None) == "Living Room",
          "Speaker select == Living Room")
    check(states.get(K_FAV_SEL) is not None and states[K_FAV_SEL].missing_state,
          "Favorite select is missing_state while nothing is playing")
    check(getattr(states.get(ROOM_NAME_KEYS[1]), "state", None) == "Kitchen",
          "Room 2 text sensor == Kitchen")
    check(states.get(ROOM_NAME_KEYS[3]) is not None and states[ROOM_NAME_KEYS[3]].missing_state,
          "Room 4 is missing_state (unused slot)")
    check(getattr(states.get(ROOM_VOLUME_KEYS[0]), "state", None) == 25.0, "Room volume 1 == 25")
    log = args.log
    async def send_and_wait(label, send, key, pred, expect_cmd, timeout=0.3):
        """Sends a command and waits for a matching state push; latency is send to push."""
        before = len(fake_cmds(log))
        t0 = time.monotonic()
        send()
        ok = await wait_for(lambda: key in stamp and stamp[key] >= t0 and pred(states[key]), timeout)
        dt = (time.monotonic() - t0) * 1000
        check(ok, f"{label}: state echo within {int(timeout*1000)} ms (took {dt:.0f} ms)")
        new = fake_cmds(log)[before:]
        check(new == [expect_cmd], f"{label}: FakeSonos log == {[expect_cmd]} (got {new})")
        await asyncio.sleep(0.25)  # keeps the per-session token bucket (5 per second) filled
    def mp_is(st):
        return lambda s: isinstance(s, MediaPlayerEntityState) and s.state == st
    def mpc(**kw):
        return lambda: client.media_player_command(K_SONOS, **kw)
    await send_and_wait("media_player PLAY", mpc(command=MediaPlayerCommand.PLAY),
                        K_SONOS, mp_is(MediaPlayerState.PLAYING), "play")
    await send_and_wait("media_player PAUSE", mpc(command=MediaPlayerCommand.PAUSE),
                        K_SONOS, mp_is(MediaPlayerState.PAUSED), "pause")
    await send_and_wait("media_player PLAY again", mpc(command=MediaPlayerCommand.PLAY),
                        K_SONOS, mp_is(MediaPlayerState.PLAYING), "play")
    await send_and_wait("media_player STOP maps to pause", mpc(command=MediaPlayerCommand.STOP),
                        K_SONOS, mp_is(MediaPlayerState.PAUSED), "pause")
    await send_and_wait("media_player TOGGLE", mpc(command=MediaPlayerCommand.TOGGLE),
                        K_SONOS, mp_is(MediaPlayerState.PLAYING), "play")
    await send_and_wait("media_player volume 0.4", mpc(volume=0.4), K_SONOS,
                        lambda s: isinstance(s, MediaPlayerEntityState) and abs(s.volume - 0.4) < 0.005,
                        "volume 40")
    await send_and_wait("media_player MUTE", mpc(command=MediaPlayerCommand.MUTE), K_SONOS,
                        lambda s: isinstance(s, MediaPlayerEntityState) and s.muted, "mute 1")
    await send_and_wait("media_player UNMUTE", mpc(command=MediaPlayerCommand.UNMUTE), K_SONOS,
                        lambda s: isinstance(s, MediaPlayerEntityState) and not s.muted, "mute 0")
    await send_and_wait("media_player VOLUME_UP", mpc(command=MediaPlayerCommand.VOLUME_UP), K_SONOS,
                        lambda s: isinstance(s, MediaPlayerEntityState) and abs(s.volume - 0.45) < 0.005,
                        "volume_step 5")
    url = "http://192.168.1.10:8123/local/a.mp3"
    # Nothing in the media_player state changes (already playing); Now playing does,
    # and a text sensor is pushed at most every 2 s.
    await send_and_wait("media_player play_media URL", mpc(media_url=url), 0xF1142A44,
                        lambda s: s.state == "Media URL", f"play_media scheme=http len={len(url)}",
                        timeout=2.6)
    await send_and_wait("select Speaker = Kitchen", lambda: client.select_command(K_SPEAKER_SEL, "Kitchen"),
                        K_SPEAKER_SEL, lambda s: s.state == "Kitchen", "select_speaker Kitchen")
    await send_and_wait("select Favorite = Chill Mix", lambda: client.select_command(K_FAV_SEL, "Chill Mix"),
                        K_FAV_SEL, lambda s: s.state == "Chill Mix" and not s.missing_state, "favorite 2")
    await send_and_wait("select Recent = Podcast Daily", lambda: client.select_command(K_REC_SEL, "Podcast Daily"),
                        K_REC_SEL, lambda s: s.state == "Podcast Daily" and not s.missing_state, "recent 1")
    check(await wait_for(lambda: states[K_FAV_SEL].missing_state, 1),
          "Favorite select goes to missing_state once a Recent plays")
    await send_and_wait("number Volume = 55", lambda: client.number_command(K_VOLUME, 55.0),
                        K_VOLUME, lambda s: s.state == 55.0, "volume 55")
    await send_and_wait("number Room volume 2 = 70", lambda: client.number_command(ROOM_VOLUME_KEYS[1], 70.0),
                        ROOM_VOLUME_KEYS[1], lambda s: s.state == 70.0, "room_volume 2 70")
    for label, key, exp in (("button Next", K_NEXT, "next"), ("button Previous", K_PREV, "previous")):
        before = len(fake_cmds(log))
        client.button_command(key)
        await asyncio.sleep(0.3)
        check(fake_cmds(log)[before:] == [exp], f"{label}: FakeSonos log == {[exp]}")
    before = len(fake_cmds(log))
    client.button_command(K_PAUSE)
    await asyncio.sleep(0.3)
    check(fake_cmds(log)[before:] == ["pause"], "button Pause while playing: FakeSonos log == ['pause']")
    check(mp_is(MediaPlayerState.PAUSED)(states[K_SONOS]), "media_player echoes PAUSED after the Pause button")
    before = len(fake_cmds(log))
    client.button_command(K_PAUSE)
    await asyncio.sleep(0.3)
    check(fake_cmds(log)[before:] == [], "button Pause while paused is a no-op")
    client.button_command(K_PLAY)
    await asyncio.sleep(0.3)
    check(mp_is(MediaPlayerState.PLAYING)(states[K_SONOS]), "button Play starts playback")
    await asyncio.sleep(0.5)
    # Refused commands: nothing may reach the FakeSonos.
    d0 = last_drops(log)
    before = len(fake_cmds(log))
    bad_urls = ("http://127.0.0.1:8123/a.mp3", "http://localhost/a.mp3", "ftp://192.168.1.10/a.mp3",
                "http://user@192.168.1.10/a.mp3", "http://169.254.1.1/a.mp3", "http:///a.mp3")
    for u in bad_urls:
        client.media_player_command(K_SONOS, media_url=u)
        await asyncio.sleep(0.25)
    client.select_command(K_SPEAKER_SEL, "No Such Room")
    await asyncio.sleep(0.25)
    client.number_command(ROOM_VOLUME_KEYS[5], 40.0)          # slot 6 is unused
    await asyncio.sleep(0.25)
    client.number_command(K_VOLUME, 150.0)                     # out of range
    await asyncio.sleep(0.25)
    client.number_command(K_VOLUME, float("nan"))              # not finite
    await asyncio.sleep(0.25)
    client.media_player_command(K_SONOS, command=MediaPlayerCommand.ENQUEUE)
    await asyncio.sleep(0.25)
    client.media_player_command(K_SONOS, media_url="http://192.168.1.10/a.mp3", announcement=True)
    await asyncio.sleep(0.4)
    got = fake_cmds(log)[before:]
    check(got == [], f"refused commands (bad URLs, unknown option, unused slot, out of range, NaN, ENQUEUE, announcement) never reach the FakeSonos (got {got})")
    d1 = last_drops(log)
    dropped = d1.get("total", 0) - d0.get("total", 0)
    check(dropped >= 12, f"the session counted the refused commands as drops (+{dropped}: {d1})")
    check(d1.get("unknown_option", 0) > d0.get("unknown_option", 0), "unknown option counted")
    check(d1.get("slot_unused", 0) > d0.get("slot_unused", 0), "unused slot counted")
    check(d1.get("bad_arg", 0) - d0.get("bad_arg", 0) >= 8, "bad URLs, out of range and NaN counted as bad_arg")
    check(d1.get("unsupported", 0) - d0.get("unsupported", 0) >= 2, "ENQUEUE and announcement counted as unsupported")
    # Restart opt-in: listed here because the server runs with --restart.
    await asyncio.sleep(1.0)
    before = len(fake_cmds(log))
    client.button_command(K_RESTART)
    await asyncio.sleep(0.4)
    check(fake_cmds(log)[before:] == ["restart"], "Restart button reaches the FakeSonos with --restart")
    # Flood: 100 Previous presses in a tight loop meet the token bucket (burst 10, 5 per second).
    await asyncio.sleep(2.5)
    before = len(fake_cmds(log))
    d0 = last_drops(log)
    for _ in range(100):
        client.button_command(K_PREV)
    await asyncio.sleep(1.0)
    ran = len(fake_cmds(log)) - before
    d1 = last_drops(log)
    rate = d1.get("rate", 0) - d0.get("rate", 0)
    check(1 <= ran <= 16, f"flood of 100 commands: {ran} executed (burst 10 plus refill, at most 16)")
    check(rate >= 80, f"flood of 100 commands: {rate} dropped by the token bucket (>= 80)")
    check(not lost, "connection survived the flood")
    # Idle hold across the client's keepalive Ping (sent after about 2 keepalive intervals).
    print(f"[control] idle for {args.hold} s, the client Ping crosses the Noise channel")
    await asyncio.sleep(args.hold)
    check(not lost, "still connected after the idle hold (no on_stop)")
    info2 = await asyncio.wait_for(client.device_info(), 10)
    check(info2.name == NAME, "encrypted channel still usable after the hold (device_info)")
    await asyncio.wait_for(client.disconnect(), 10)
    check(True, "clean disconnect")
    await asyncio.sleep(0.3)
async def run_reject(args):
    print("[reject] wrong key")
    client = APIClient("127.0.0.1", args.port, None, noise_psk=args.wrong_psk, expected_name=NAME)
    try:
        await asyncio.wait_for(client.connect(login=True), 10)
        check(False, "wrong key must not connect")
        await client.disconnect()
    except InvalidEncryptionKeyAPIError:
        check(True, "wrong key -> InvalidEncryptionKeyAPIError")
    except Exception as ex:  # noqa: BLE001
        check(False, f"wrong key -> InvalidEncryptionKeyAPIError (got {type(ex).__name__}: {ex})")
    await asyncio.sleep(0.3)
    print("[reject] plaintext client against a control-on server")
    client = APIClient("127.0.0.1", args.port, None, noise_psk=None, expected_name=NAME)
    try:
        await asyncio.wait_for(client.connect(login=True), 10)
        check(False, "plaintext must not connect")
        await client.disconnect()
    except RequiresEncryptionAPIError:
        check(True, "plaintext -> RequiresEncryptionAPIError")
    except Exception as ex:  # noqa: BLE001
        check(False, f"plaintext -> RequiresEncryptionAPIError (got {type(ex).__name__}: {ex})")
    await asyncio.sleep(0.3)
    print("[reject] right key, restart not allowed")
    client = APIClient("127.0.0.1", args.port, None, noise_psk=args.psk, expected_name=NAME)
    await asyncio.wait_for(client.connect(login=True), 10)
    entities, _ = await asyncio.wait_for(client.list_entities_services(), 10)
    check_listing(entities, False)
    before = len(fake_cmds(args.log))
    client.button_command(K_RESTART)
    await asyncio.sleep(0.4)
    check(fake_cmds(args.log)[before:] == [], "a Restart press for an unlisted button never reaches the FakeSonos")
    await asyncio.wait_for(client.disconnect(), 10)
    check(True, "clean disconnect")
    await asyncio.sleep(0.3)

def main():
    ap = argparse.ArgumentParser()
    sub = ap.add_subparsers(dest="cmd", required=True)
    a = sub.add_parser("api")
    a.add_argument("--port", type=int, required=True)
    a.add_argument("--debug", action="store_true")
    a.add_argument("--version", required=True)
    a.add_argument("--hold", type=float, default=25.0)
    a.add_argument("--quiet", action="store_true")
    c = sub.add_parser("control")
    c.add_argument("--port", type=int, required=True)
    c.add_argument("--psk", required=True)
    c.add_argument("--version", required=True)
    c.add_argument("--log", required=True)
    c.add_argument("--hold", type=float, default=45.0)
    r = sub.add_parser("reject")
    r.add_argument("--port", type=int, required=True)
    r.add_argument("--psk", required=True)
    r.add_argument("--wrong-psk", required=True)
    r.add_argument("--log", required=True)
    m = sub.add_parser("mdns")
    m.add_argument("--udp-port", type=int, required=True)
    m.add_argument("--tcp-port", type=int, required=True)
    args = ap.parse_args()
    if args.cmd == "api":
        asyncio.run(run_api(args))
    elif args.cmd == "control":
        asyncio.run(run_control(args))
    elif args.cmd == "reject":
        asyncio.run(run_reject(args))
    else:
        run_mdns(args)
    if failures:
        print(f"RESULT: FAIL ({len(failures)} failed)")
        sys.exit(1)
    print("RESULT: PASS")


if __name__ == "__main__":
    main()

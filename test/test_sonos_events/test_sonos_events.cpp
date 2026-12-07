/**
 * Host tests for include/sonos_events_logic.h: the NOTIFY request parser, the
 * LastChange parsers on realistic Sonos payloads, and the subscription table.
 *
 *     pio test -e native -f test_sonos_events
 */
#include <unity.h>
#include <string>
#include "sonos_events_logic.h"
using namespace sonos_events;
void setUp(void) {}
void tearDown(void) {}

// One level of XML entity encoding, as the speaker applies it.
static std::string enc(const std::string& s) {
    std::string o;
    for (char c : s) {
        switch (c) {
            case '&': o += "&amp;"; break;
            case '<': o += "&lt;"; break;
            case '>': o += "&gt;"; break;
            case '"': o += "&quot;"; break;
            default: o += c;
        }
    }
    return o;
}
static std::string propertySet(const std::string& inner) {
    return "<?xml version=\"1.0\"?><e:propertyset xmlns:e=\"urn:schemas-upnp-org:event-1-0\">"
           "<e:property>" + inner + "</e:property></e:propertyset>";
}
static std::string lastChange(const std::string& event) {
    return propertySet("<LastChange>" + enc(event) + "</LastChange>");
}
static std::string notifyRequest(const std::string& body, int slot, const char* sid) {
    char head[256];
    snprintf(head, sizeof(head),
             "NOTIFY /evt/%d HTTP/1.1\r\nHOST: 192.168.1.50:3400\r\n"
             "CONTENT-TYPE: text/xml; charset=\"utf-8\"\r\nNT: upnp:event\r\nNTS: upnp:propchange\r\n"
             "SID: %s\r\nSEQ: 0\r\nCONTENT-LENGTH: %u\r\n\r\n",
             slot, sid, (unsigned)body.size());
    return std::string(head) + body;
}
static const char* RC_EVENT =
    "<Event xmlns=\"urn:schemas-upnp-org:metadata-1-0/RCS/\"><InstanceID val=\"0\">"
    "<Volume channel=\"Master\" val=\"25\"/><Volume channel=\"LF\" val=\"100\"/>"
    "<Volume channel=\"RF\" val=\"100\"/><Mute channel=\"Master\" val=\"0\"/>"
    "<Mute channel=\"LF\" val=\"0\"/><Mute channel=\"RF\" val=\"0\"/>"
    "<Bass val=\"0\"/><Treble val=\"0\"/><Loudness channel=\"Master\" val=\"1\"/>"
    "<OutputFixed val=\"0\"/><SpeakerSize val=\"5\"/><SubGain val=\"0\"/>"
    "<VolumeDB channel=\"Master\" val=\"-30\"/></InstanceID></Event>";

void test_rendering_control_master_lf_rf_mute(void) {
    const std::string body = lastChange(RC_EVENT);
    char scratch[4096];
    RenderingEvent e;
    TEST_ASSERT_TRUE(parseRenderingControl(body.c_str(), body.size(), scratch, sizeof(scratch), e));
    TEST_ASSERT_EQUAL(25, e.master);
    TEST_ASSERT_EQUAL(100, e.lf);
    TEST_ASSERT_EQUAL(100, e.rf);
    TEST_ASSERT_EQUAL(0, e.mute);
    TEST_ASSERT_FALSE(e.truncated);
}
void test_rendering_control_mute_on_and_noise_only(void) {
    char scratch[2048];
    RenderingEvent e;
    std::string b = lastChange("<Event><InstanceID val=\"0\"><Mute channel=\"Master\" val=\"1\"/></InstanceID></Event>");
    TEST_ASSERT_TRUE(parseRenderingControl(b.c_str(), b.size(), scratch, sizeof(scratch), e));
    TEST_ASSERT_EQUAL(-1, e.master);
    TEST_ASSERT_EQUAL(1, e.mute);
    b = lastChange("<Event><InstanceID val=\"0\"><Bass val=\"2\"/><Treble val=\"-1\"/>"
                   "<VolumeDB channel=\"Master\" val=\"-30\"/></InstanceID></Event>");
    TEST_ASSERT_FALSE(parseRenderingControl(b.c_str(), b.size(), scratch, sizeof(scratch), e));
    TEST_ASSERT_EQUAL(-1, e.master);
}
void test_rendering_control_out_of_range_volume_ignored(void) {
    char scratch[2048];
    RenderingEvent e;
    std::string b = lastChange("<Event><InstanceID val=\"0\"><Volume channel=\"Master\" val=\"250\"/></InstanceID></Event>");
    TEST_ASSERT_FALSE(parseRenderingControl(b.c_str(), b.size(), scratch, sizeof(scratch), e));
}
void test_group_rendering_volume_25(void) {
    std::string b = "<e:propertyset xmlns:e=\"urn:schemas-upnp-org:event-1-0\"><e:property><GroupVolume>25</GroupVolume></e:property>"
                    "<e:property><GroupMute>0</GroupMute></e:property>"
                    "<e:property><GroupVolumeChangeable>1</GroupVolumeChangeable></e:property></e:propertyset>";
    char scratch[1024];
    GroupEvent g;
    TEST_ASSERT_TRUE(parseGroupRendering(b.c_str(), b.size(), scratch, sizeof(scratch), g));
    TEST_ASSERT_EQUAL(25, g.volume);
    TEST_ASSERT_EQUAL(0, g.mute);
}
static std::string didl(const char* title, const char* artist, const char* album, const char* art) {
    return std::string("<DIDL-Lite xmlns:dc=\"http://purl.org/dc/elements/1.1/\" "
                       "xmlns:upnp=\"urn:schemas-upnp-org:metadata-1-0/upnp/\" "
                       "xmlns=\"urn:schemas-upnp-org:metadata-1-0/DIDL-Lite/\"><item id=\"-1\" parentID=\"-1\" restricted=\"true\">") +
           "<res protocolInfo=\"sonos.com-http:*:audio/mpeg:*\">x-sonosapi-hls:abc</res>" +
           "<upnp:albumArtURI>" + enc(art) + "</upnp:albumArtURI>" +
           "<dc:title>" + enc(title) + "</dc:title><upnp:class>object.item.audioItem.musicTrack</upnp:class>" +
           "<dc:creator>" + enc(artist) + "</dc:creator><upnp:album>" + enc(album) + "</upnp:album></item></DIDL-Lite>";
}
static std::string avEvent(const char* state, const std::string& meta) {
    return std::string("<Event xmlns=\"urn:schemas-upnp-org:metadata-1-0/AVT/\" xmlns:r=\"urn:schemas-rinconnetworks-com:metadata-1-0/\">"
                       "<InstanceID val=\"0\"><TransportState val=\"") + state + "\"/>" +
           "<CurrentTrackMetaData val=\"" + enc(meta) + "\"/><CurrentTrackDuration val=\"0:03:47\"/></InstanceID></Event>";
}
void test_avtransport_playing_with_metadata_and_amp(void) {
    const std::string body = lastChange(avEvent("PLAYING",
        didl("Fire & Ice <live>", "Simon & Garfunkel", "Greatest Hits", "/getaa?s=1&u=x-sonos-http%3atrack.mp3&v=7")));
    char scratch[6144];
    AvEvent a;
    TEST_ASSERT_TRUE(parseAvTransport(body.c_str(), body.size(), scratch, sizeof(scratch), a));
    TEST_ASSERT_EQUAL(TR_PLAYING, a.state);
    TEST_ASSERT_TRUE(a.hasTrack);
    TEST_ASSERT_EQUAL_STRING("Fire & Ice <live>", a.title);
    TEST_ASSERT_EQUAL_STRING("Simon & Garfunkel", a.artist);
    TEST_ASSERT_EQUAL_STRING("Greatest Hits", a.album);
    TEST_ASSERT_EQUAL_STRING("/getaa?s=1&u=x-sonos-http%3atrack.mp3&v=7", a.artUri);
}
void test_avtransport_states(void) {
    char scratch[6144];
    AvEvent a;
    const char* names[] = {"PAUSED_PLAYBACK", "TRANSITIONING", "STOPPED", "PLAYING"};
    const Transport want[] = {TR_PAUSED, TR_TRANSITIONING, TR_STOPPED, TR_PLAYING};
    for (int i = 0; i < 4; i++) {
        std::string b = lastChange("<Event><InstanceID val=\"0\"><TransportState val=\"" + std::string(names[i]) + "\"/></InstanceID></Event>");
        TEST_ASSERT_TRUE(parseAvTransport(b.c_str(), b.size(), scratch, sizeof(scratch), a));
        TEST_ASSERT_EQUAL(want[i], a.state);
        TEST_ASSERT_FALSE(a.hasTrack);
    }
}
void test_avtransport_long_title_truncates(void) {
    std::string longTitle(300, 'x');
    const std::string body = lastChange(avEvent("PLAYING", didl(longTitle.c_str(), "A", "B", "/a")));
    char scratch[6144];
    AvEvent a;
    TEST_ASSERT_TRUE(parseAvTransport(body.c_str(), body.size(), scratch, sizeof(scratch), a));
    TEST_ASSERT_EQUAL(sizeof(a.title) - 1, strlen(a.title));
    TEST_ASSERT_EQUAL_STRING("A", a.artist);
}
void test_zone_group_state_presence(void) {
    const std::string zgs = "<ZoneGroups><ZoneGroup Coordinator=\"RINCON_1\" ID=\"RINCON_1:1\"><ZoneGroupMember UUID=\"RINCON_1\"/></ZoneGroup></ZoneGroups>";
    const std::string body = propertySet("<ZoneGroupState>" + enc(zgs) + "</ZoneGroupState>");
    size_t off = 0, n = 0;
    TEST_ASSERT_TRUE(zoneGroupState(body.c_str(), body.size(), &off, &n));
    TEST_ASSERT_EQUAL(enc(zgs).size(), n);
    TEST_ASSERT_EQUAL(0, memcmp(body.c_str() + off, enc(zgs).c_str(), n));
    const std::string none = propertySet("<ThirdPartyMediaServers>x</ThirdPartyMediaServers>");
    TEST_ASSERT_FALSE(zoneGroupState(none.c_str(), none.size(), &off, &n));
}
void test_truncated_body_is_incomplete_and_unparsable(void) {
    const std::string body = lastChange(RC_EVENT);
    const std::string req = notifyRequest(body, 2, "uuid:RINCON_ABC01400-sub_0000000123");
    Request r;
    TEST_ASSERT_TRUE(parseRequest(req.c_str(), req.size(), r));
    TEST_ASSERT_TRUE(r.notify);
    TEST_ASSERT_TRUE(r.complete(req.size()));
    TEST_ASSERT_FALSE(r.complete(req.size() - 10));
    // Cut mid-header: more bytes needed.
    Request h;
    TEST_ASSERT_FALSE(parseRequest(req.c_str(), 40, h));
    TEST_ASSERT_FALSE(h.valid);
    // A LastChange cut before any reading yields nothing rather than garbage.
    char scratch[4096];
    RenderingEvent e;
    const std::string cut = body.substr(0, body.find("Volume") - 4);   // cut before the first reading
    TEST_ASSERT_FALSE(parseRenderingControl(cut.c_str(), cut.size(), scratch, sizeof(scratch), e));
}
void test_request_fields(void) {
    const std::string req = notifyRequest("<x/>", 5, "uuid:RINCON_ABC01400-sub_0000000123");
    Request r;
    TEST_ASSERT_TRUE(parseRequest(req.c_str(), req.size(), r));
    TEST_ASSERT_EQUAL(5, r.slot);
    TEST_ASSERT_EQUAL_STRING("uuid:RINCON_ABC01400-sub_0000000123", r.sid);
    TEST_ASSERT_EQUAL(4, r.contentLength);
    TEST_ASSERT_EQUAL(req.size(), r.total());
    const char* get = "GET / HTTP/1.1\r\nHost: x\r\n\r\n";
    TEST_ASSERT_TRUE(parseRequest(get, strlen(get), r));
    TEST_ASSERT_FALSE(r.notify);
    TEST_ASSERT_EQUAL(-1, r.slot);
}
void test_two_notifies_in_one_buffer(void) {
    const std::string a = notifyRequest(lastChange(RC_EVENT), 0, "uuid:A");
    const std::string b = notifyRequest(propertySet("<GroupVolume>40</GroupVolume>"), 1, "uuid:B");
    const std::string both = a + b;
    Request r1, r2;
    TEST_ASSERT_TRUE(parseRequest(both.c_str(), both.size(), r1));
    TEST_ASSERT_EQUAL(a.size(), r1.total());
    TEST_ASSERT_EQUAL_STRING("uuid:A", r1.sid);
    TEST_ASSERT_TRUE(parseRequest(both.c_str() + r1.total(), both.size() - r1.total(), r2));
    TEST_ASSERT_EQUAL_STRING("uuid:B", r2.sid);
    TEST_ASSERT_EQUAL(1, r2.slot);
    TEST_ASSERT_EQUAL(b.size(), r2.total());
}
void test_oversize_body_flagged(void) {
    const std::string req = notifyRequest(std::string(MAX_BODY + 1, 'a'), 0, "uuid:A");
    Request r;
    TEST_ASSERT_TRUE(parseRequest(req.c_str(), req.size(), r));
    TEST_ASSERT_TRUE(r.tooBig);
    const std::string ok = notifyRequest(std::string(MAX_BODY, 'a'), 0, "uuid:A");
    TEST_ASSERT_TRUE(parseRequest(ok.c_str(), ok.size(), r));
    TEST_ASSERT_FALSE(r.tooBig);
}
void test_decode_in_place(void) {
    char s[] = "a &lt;b&gt; &amp;amp; &quot;q&quot; &apos;x&apos; &#65; &unknown; &";
    decodeInPlace(s, strlen(s));
    TEST_ASSERT_EQUAL_STRING("a <b> &amp; \"q\" 'x' A &unknown; &", s);
}
// ---- subscriptions ----------------------------------------------------------
static const uint32_t IPA = 0xC0A80132u, IPB = 0xC0A80133u;
static Want W(uint32_t ip, uint8_t svc) { Want w; w.ip = ip; w.svc = svc; return w; }
void test_sync_adds_and_removes(void) {
    Table t;
    SyncResult r;
    Want w1[] = {W(IPA, SVC_GROUP_RENDERING), W(IPA, SVC_RENDERING), W(IPB, SVC_RENDERING)};
    sync(t, w1, 3, r);
    TEST_ASSERT_EQUAL(3, r.nAdded);
    TEST_ASSERT_EQUAL(0, r.nLeavers);
    onGranted(t.s[findSub(t, IPB, SVC_RENDERING)], "uuid:B-sub_1", 1800, 1000);
    Want w2[] = {W(IPA, SVC_GROUP_RENDERING), W(IPA, SVC_RENDERING)};
    sync(t, w2, 2, r);
    TEST_ASSERT_EQUAL(0, r.nAdded);
    TEST_ASSERT_EQUAL(1, r.nLeavers);
    TEST_ASSERT_EQUAL_STRING("uuid:B-sub_1", r.leavers[0].sid);
    TEST_ASSERT_EQUAL(-1, findSub(t, IPB, SVC_RENDERING));
    sync(t, w2, 2, r);              // idempotent
    TEST_ASSERT_EQUAL(0, r.nAdded);
    TEST_ASSERT_EQUAL(0, r.nLeavers);
}
void test_sid_match_and_mismatch(void) {
    Table t;
    SyncResult r;
    Want w[] = {W(IPA, SVC_RENDERING), W(IPB, SVC_RENDERING)};
    sync(t, w, 2, r);
    const int a = findSub(t, IPA, SVC_RENDERING), b = findSub(t, IPB, SVC_RENDERING);
    TEST_ASSERT_EQUAL(-1, matchNotify(t, a, "uuid:A-sub_1"));   // not active yet
    onGranted(t.s[a], "uuid:A-sub_1", 1800, 0);
    onGranted(t.s[b], "uuid:B-sub_1", 1800, 0);
    TEST_ASSERT_EQUAL(a, matchNotify(t, a, "uuid:A-sub_1"));
    TEST_ASSERT_EQUAL(-1, matchNotify(t, a, "uuid:B-sub_1"));   // right SID, wrong slot
    TEST_ASSERT_EQUAL(-1, matchNotify(t, a, "uuid:other"));
    TEST_ASSERT_EQUAL(-1, matchNotify(t, 7, "uuid:A-sub_1"));
    TEST_ASSERT_EQUAL(-1, matchNotify(t, -1, "uuid:A-sub_1"));
    TEST_ASSERT_EQUAL(b, findBySid(t, "uuid:B-sub_1"));
    TEST_ASSERT_EQUAL(-1, findBySid(t, "uuid:none"));
    TEST_ASSERT_EQUAL(-1, findBySid(t, ""));
}
void test_parse_timeout(void) {
    TEST_ASSERT_EQUAL(1800, parseTimeout("Second-1800"));
    TEST_ASSERT_EQUAL(0, parseTimeout("infinite"));
    TEST_ASSERT_EQUAL(0, parseTimeout("Second-"));
    TEST_ASSERT_EQUAL(0, parseTimeout(nullptr));
    TEST_ASSERT_EQUAL(1800, clampGranted(0));
    TEST_ASSERT_EQUAL(60, clampGranted(5));
    TEST_ASSERT_EQUAL(86400, clampGranted(999999));
}
void test_renew_at_half_and_expiry_across_wrap(void) {
    Sub s;
    s.used = true;
    const uint32_t t0 = 0xFFFFF000u;                 // grant 1800 s crosses the wrap
    onGranted(s, "uuid:A", 1800, t0);
    TEST_ASSERT_FALSE(renewDue(s, t0 + 899999u));
    TEST_ASSERT_TRUE(renewDue(s, t0 + 900000u));
    TEST_ASSERT_FALSE(expired(s, t0 + 1799999u));
    TEST_ASSERT_TRUE(expired(s, t0 + 1800000u));
    TEST_ASSERT_TRUE(elapsed(0x10u, 0xFFFFFFF0u, 0x20u));
}
void test_backoff_ladder_and_pause(void) {
    TEST_ASSERT_EQUAL(0, backoffMs(0));
    TEST_ASSERT_EQUAL(5000, backoffMs(1));
    TEST_ASSERT_EQUAL(10000, backoffMs(2));
    TEST_ASSERT_EQUAL(20000, backoffMs(3));
    TEST_ASSERT_EQUAL(40000, backoffMs(4));
    TEST_ASSERT_EQUAL(80000, backoffMs(5));
    TEST_ASSERT_EQUAL(300000, backoffMs(9));
    TEST_ASSERT_EQUAL(300000, backoffMs(200));
    Sub s;
    s.used = true;
    for (int i = 0; i < 4; i++) onFail(s, 100);
    TEST_ASSERT_FALSE(pausedAfter(s));
    onFail(s, 100);
    TEST_ASSERT_TRUE(pausedAfter(s));
    onGranted(s, "uuid:A", 1800, 200);
    TEST_ASSERT_FALSE(pausedAfter(s));
}
void test_next_action_order_and_backoff(void) {
    Table t;
    SyncResult r;
    Want w[] = {W(IPA, SVC_RENDERING), W(IPB, SVC_RENDERING)};
    sync(t, w, 2, r);
    int slot = -1;
    TEST_ASSERT_EQUAL(ACT_SUBSCRIBE, nextAction(t, 1000, &slot));
    const int a = findSub(t, IPA, SVC_RENDERING), b = findSub(t, IPB, SVC_RENDERING);
    onGranted(t.s[a], "uuid:A", 1800, 1000);
    onFail(t.s[b], 1000);
    TEST_ASSERT_EQUAL(ACT_NONE, nextAction(t, 1000 + 4999, &slot));   // backing off
    TEST_ASSERT_EQUAL(ACT_SUBSCRIBE, nextAction(t, 1000 + 5000, &slot));
    TEST_ASSERT_EQUAL(b, slot);
    onGranted(t.s[b], "uuid:B", 1800, 7000);
    TEST_ASSERT_TRUE(healthy(t, 8000));
    // A's renewal comes first, ahead of anything else.
    TEST_ASSERT_EQUAL(ACT_RENEW, nextAction(t, 1000 + 900000, &slot));
    TEST_ASSERT_EQUAL(a, slot);
    // A failed renewal becomes a fresh subscribe after the back-off.
    onFail(t.s[a], 1000 + 900000);
    TEST_ASSERT_EQUAL('\0', t.s[a].sid[0]);
    TEST_ASSERT_FALSE(healthy(t, 1000 + 900001));
}
void test_expired_sub_resubscribes_and_health(void) {
    Table t;
    SyncResult r;
    Want w[] = {W(IPA, SVC_RENDERING)};
    TEST_ASSERT_FALSE(healthy(t, 0));                       // empty table is not healthy
    sync(t, w, 1, r);
    onGranted(t.s[0], "uuid:A", 100, 0);
    TEST_ASSERT_TRUE(healthy(t, 99999));
    int slot = -1;
    TEST_ASSERT_EQUAL(ACT_SUBSCRIBE, nextAction(t, 100000 + 1, &slot));   // missed renewals: renew is skipped, expired
    TEST_ASSERT_FALSE(healthy(t, 100000 + 1));
}
int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_rendering_control_master_lf_rf_mute);
    RUN_TEST(test_rendering_control_mute_on_and_noise_only);
    RUN_TEST(test_rendering_control_out_of_range_volume_ignored);
    RUN_TEST(test_group_rendering_volume_25);
    RUN_TEST(test_avtransport_playing_with_metadata_and_amp);
    RUN_TEST(test_avtransport_states);
    RUN_TEST(test_avtransport_long_title_truncates);
    RUN_TEST(test_zone_group_state_presence);
    RUN_TEST(test_truncated_body_is_incomplete_and_unparsable);
    RUN_TEST(test_request_fields);
    RUN_TEST(test_two_notifies_in_one_buffer);
    RUN_TEST(test_oversize_body_flagged);
    RUN_TEST(test_decode_in_place);
    RUN_TEST(test_sync_adds_and_removes);
    RUN_TEST(test_sid_match_and_mismatch);
    RUN_TEST(test_parse_timeout);
    RUN_TEST(test_renew_at_half_and_expiry_across_wrap);
    RUN_TEST(test_backoff_ladder_and_pause);
    RUN_TEST(test_next_action_order_and_backoff);
    RUN_TEST(test_expired_sub_resubscribes_and_health);
    return UNITY_END();
}

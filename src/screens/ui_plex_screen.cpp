/**
 * Plex music source UI: the Settings > General card, the server/token screen and
 * the browse screens reached from the Sources tile.
 *
 * Threading: every Plex network call blocks (plex_client.h), so each runs on a
 * one-shot task with an internal-SRAM stack. Results are handed to the LVGL task
 * through a flag or a queue and drawn by one lv_timer. The only work done in an
 * event handler is plexSaveConfig()/plexSetEnabled(), which write NVS on
 * mainAppTask like every other NVS write from a settings handler.
 * Nothing here displays or logs a URL or a token; row text comes from plex::Row.
 */
#include <new>
#include <string.h>
#include "ui_common.h"
#include "config.h"
#include "ui_settings_card.h"
#include "ui_fonts.h"
#include "amber_icons.h"
#include "ui_icons.h"
#include "amber.h"
#include "plex_client.h"
#include "ui_plex.h"

lv_obj_t* createSettingsSidebar(lv_obj_t* screen, int activeIdx);

// ============================================================================
// Shared poll timer
// ============================================================================
static void plexUiPoll(lv_timer_t*);
static lv_timer_t* s_poll = nullptr;

static void ensurePoll() {
    if (!s_poll) s_poll = lv_timer_create(plexUiPoll, 150, nullptr);
}

// ============================================================================
// Settings > General card
// ============================================================================
static lv_obj_t* sw_plex_enable = nullptr;
static lv_obj_t* lbl_plex_status = nullptr;

static void plexCardRefresh() {
    if (!sw_plex_enable) return;
    if (plexEnabled()) lv_obj_add_state(sw_plex_enable, LV_STATE_CHECKED);
    else               lv_obj_remove_state(sw_plex_enable, LV_STATE_CHECKED);

    char buf[96];
    const char* host = plexHost();
    if (!host || !host[0]) {
        snprintf(buf, sizeof(buf), "Not set up");
    } else if (plexHasToken()) {
        snprintf(buf, sizeof(buf), "%s:%d, token saved, %u characters",
                 host, plexPort(), (unsigned)plexTokenLen());
    } else {
        snprintf(buf, sizeof(buf), "%s:%d, no token", host, plexPort());
    }
    lv_label_set_text(lbl_plex_status, buf);
}

void addPlexCard(lv_obj_t* content) {
    lv_obj_t* card = addCard(content, "Plex");

    lv_obj_t* slot = addSettingRow(card, "Enable",
                                   "Adds a Plex tile to Sources so you can play music from "
                                   "a Plex Media Server on your network.",
                                   true);
    sw_plex_enable = addSwitch(slot, false);
    lv_obj_add_event_cb(sw_plex_enable, [](lv_event_t* e) {
        lv_obj_t* sw = (lv_obj_t*)lv_event_get_target(e);
        plexSetEnabled(lv_obj_has_state(sw, LV_STATE_CHECKED));   // NVS write, mainAppTask
        plexCardRefresh();
    }, LV_EVENT_VALUE_CHANGED, NULL);

    slot = addSettingRow(card, "Server", NULL, false);
    lv_obj_t* btn = lv_button_create(slot);
    lv_obj_set_size(btn, SX(110), SY(38));
    lv_obj_set_style_bg_color(btn, AMB_ACCENT, 0);
    lv_obj_set_style_radius(btn, 10, 0);
    lv_obj_set_style_shadow_width(btn, 0, 0);
    lv_obj_add_event_cb(btn, [](lv_event_t*) { openPlexSettings(); }, LV_EVENT_CLICKED, NULL);
    lv_obj_t* bl = lv_label_create(btn);
    lv_label_set_text(bl, "Set up");
    lv_obj_set_style_text_color(bl, AMB_ON_ACCENT, 0);
    lv_obj_set_style_text_font(bl, &font_text_14, 0);
    lv_obj_center(bl);

    lbl_plex_status = addDescLabel(card, "Not set up");
    plexCardRefresh();

    // The General screen is built once; bring the switch and status line back in
    // line each time it is shown (Set up changes them from another screen).
    lv_obj_add_event_cb(lv_obj_get_screen(content), [](lv_event_t*) { plexCardRefresh(); },
                        LV_EVENT_SCREEN_LOAD_START, NULL);
}

// ============================================================================
// Server and token screen
// ============================================================================
static lv_obj_t* scr_plex_set   = nullptr;
static lv_obj_t* s_ta_host      = nullptr;
static lv_obj_t* s_ta_token     = nullptr;
static lv_obj_t* s_kb           = nullptr;
static lv_obj_t* s_lbl_result   = nullptr;

// Test connection hand-off. The request lives in statics because only one test
// runs at a time (s_test_busy); the token copy is wiped when the task ends.
static struct { char host[64]; int port; char token[64]; bool hasToken; } s_test_req;
static volatile bool s_test_busy  = false;
static volatile bool s_test_ready = false;
static char          s_test_text[96];

static void setResult(const char* text) {
    if (s_lbl_result) lv_label_set_text(s_lbl_result, text);
}

static void testTask(void*) {
    char out[96] = {0};
    plexTestConnection(s_test_req.host, s_test_req.port,
                       s_test_req.hasToken ? s_test_req.token : nullptr, out, sizeof(out));
    memset(s_test_req.token, 0, sizeof(s_test_req.token));
    snprintf(s_test_text, sizeof(s_test_text), "%s", out);
    __sync_synchronize();                       // text visible before the flag
    s_test_ready = true;
    s_test_busy  = false;
    vTaskDelete(NULL);
}

static void ev_plex_test(lv_event_t*) {
    if (s_test_busy) return;
    char host[64];
    int port = plex::PORT_DEFAULT;
    if (!plex::parseServerAddress(lv_textarea_get_text(s_ta_host), host, sizeof(host), &port)) {
        setResult("Enter the server as host or host:port, without http://");
        return;
    }
    snprintf(s_test_req.host, sizeof(s_test_req.host), "%s", host);
    s_test_req.port = port;
    const char* tok = lv_textarea_get_text(s_ta_token);
    s_test_req.hasToken = tok && tok[0];
    snprintf(s_test_req.token, sizeof(s_test_req.token), "%s", s_test_req.hasToken ? tok : "");
    s_test_busy = true;
    setResult("Testing...");
    ensurePoll();
    // 10 KB internal-SRAM stack: HTTPClient plus JSON parsing.
    if (xTaskCreatePinnedToCore(testTask, "PlexTest", 10240, NULL, 1, NULL, 1) != pdPASS) {
        s_test_busy = false;
        memset(s_test_req.token, 0, sizeof(s_test_req.token));
        setResult("Could not start the test");
    }
}

static void currentHostText(char* out, size_t cap) {
    const char* h = plexHost();
    if (!h || !h[0]) { out[0] = 0; return; }
    if (plexPort() == plex::PORT_DEFAULT) snprintf(out, cap, "%s", h);
    else                                  snprintf(out, cap, "%s:%d", h, plexPort());
}

static void ev_plex_save(lv_event_t*) {
    char err[64] = {0};
    // Saving a server turns the source on: a stored but disabled server would
    // leave the Sources tile missing with no hint why.
    if (plexSaveConfig(true, lv_textarea_get_text(s_ta_host), lv_textarea_get_text(s_ta_token),
                       false, err, sizeof(err))) {
        lv_textarea_set_text(s_ta_token, "");   // the widget must not hold the token
        lv_textarea_set_placeholder_text(s_ta_token, plexHasToken() ? "token (saved)" : "token (optional)");
        setResult("Saved");
    } else {
        setResult(err[0] ? err : "Could not save");
    }
}

static void ev_plex_clear(lv_event_t*) {
    char host[80];
    currentHostText(host, sizeof(host));
    char err[64] = {0};
    if (plexSaveConfig(plexEnabled(), host, nullptr, true, err, sizeof(err))) {
        lv_textarea_set_text(s_ta_token, "");
        lv_textarea_set_placeholder_text(s_ta_token, "token (optional)");
        setResult("Token cleared");
    } else {
        setResult(err[0] ? err : "Could not clear the token");
    }
}

static lv_obj_t* addPlexButton(lv_obj_t* parent, const char* text, bool primary, lv_event_cb_t cb) {
    lv_obj_t* b = lv_button_create(parent);
    lv_obj_set_size(b, SX(160), SY(38));
    lv_obj_set_style_bg_color(b, primary ? AMB_ACCENT : AMB_RAISED, 0);
    lv_obj_set_style_radius(b, 10, 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t* l = lv_label_create(b);
    lv_label_set_text(l, text);
    lv_obj_set_style_text_color(l, primary ? AMB_ON_ACCENT : AMB_TEXT, 0);
    lv_obj_set_style_text_font(l, &font_text_14, 0);
    lv_obj_center(l);
    return b;
}

static lv_obj_t* addPlexField(lv_obj_t* parent, const char* caption, const char* placeholder,
                              bool password) {
    ambOneLine(parent, &font_text_12, AMB_TEXT3, caption, 520);
    lv_obj_t* ta = lv_textarea_create(parent);
    lv_obj_set_size(ta, lv_pct(100), SY(38));
    lv_textarea_set_one_line(ta, true);
    lv_textarea_set_password_mode(ta, password);
    lv_textarea_set_placeholder_text(ta, placeholder);
    lv_obj_set_style_bg_color(ta, AMB_RAISED, 0);
    lv_obj_set_style_text_color(ta, AMB_TEXT, 0);
    lv_obj_set_style_border_color(ta, AMB_RAISED, 0);
    lv_obj_set_style_radius(ta, 8, 0);
    lv_obj_add_event_cb(ta, [](lv_event_t* e) {
        lv_obj_t* t = (lv_obj_t*)lv_event_get_target(e);
        lv_keyboard_set_textarea(s_kb, t);
        lv_obj_set_hidden(s_kb, false);
    }, LV_EVENT_FOCUSED, NULL);
    return ta;
}

void openPlexSettings(void) {
    lv_obj_t* old = scr_plex_set;
    lv_obj_t* scr = lv_obj_create(NULL);
    scr_plex_set = scr;
    lv_obj_set_style_bg_color(scr, AMB_BG, 0);
    // The widgets die with the screen; drop the pointers the timer may still use.
    // The old screen is deleted AFTER the new one is current: only the live one may clear them.
    lv_obj_add_event_cb(scr, [](lv_event_t* e) {
        if ((lv_obj_t*)lv_event_get_target(e) != scr_plex_set) return;
        s_ta_host = s_ta_token = s_kb = s_lbl_result = nullptr;
        scr_plex_set = nullptr;
    }, LV_EVENT_DELETE, NULL);

    // General is index 0: this screen is reached from the General card.
    lv_obj_t* content = createSettingsSidebar(scr, 0);
    lv_obj_set_flex_flow(content, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(content, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_scrollable(content, false);
    lv_obj_set_style_pad_row(content, SY(4), 0);
    addScreenHeader(content, "Plex server", nullptr);

    s_ta_host = addPlexField(content, "Server (host or host:port)", "192.0.2.10:32400", false);
    char hostText[80];
    currentHostText(hostText, sizeof(hostText));
    lv_textarea_set_text(s_ta_host, hostText);
    s_ta_token = addPlexField(content, "Token (optional)",
                              plexHasToken() ? "token (saved)" : "token (optional)", true);

    lv_obj_t* row = lv_obj_create(content);
    lv_obj_set_size(row, lv_pct(100), SY(44));
    lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(row, 0, 0);
    lv_obj_set_style_pad_all(row, 0, 0);
    lv_obj_set_scrollable(row, false);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(row, SX(8), 0);
    addPlexButton(row, "Save", true, ev_plex_save);
    addPlexButton(row, "Clear token", false, ev_plex_clear);
    addPlexButton(row, "Test connection", false, ev_plex_test);

    s_lbl_result = ambOneLine(content, &font_text_14, AMB_ACCENT, "", 520);

    lv_obj_t* help = addDescLabel(content,
        "Plain HTTP only: turn off Secure connections for this server in Plex. "
        "The token can stay empty if the server allows this network without sign-in. "
        "Your speakers must be able to reach the server, and the token is part of the "
        "track addresses the speakers keep in their queue. Test uses only what is typed here.");
    (void)help;

    // One keyboard on the screen root, shown on focus and hidden on ready, as on the Wi-Fi screen.
    s_kb = lv_keyboard_create(scr);
    lv_keyboard_set_textarea(s_kb, s_ta_host);
    lv_keyboard_set_mode(s_kb, LV_KEYBOARD_MODE_TEXT_LOWER);
    lv_obj_set_size(s_kb, SX(615), SY(175));
    lv_obj_align(s_kb, LV_ALIGN_BOTTOM_MID, SX(90), SY(-5));
    lv_obj_set_hidden(s_kb, true);
    lv_obj_set_style_bg_color(s_kb, AMB_CARD, 0);
    lv_obj_set_style_pad_all(s_kb, SMIN(5), 0);
    lv_obj_set_style_radius(s_kb, 10, 0);
    lv_obj_set_style_bg_color(s_kb, AMB_RAISED, LV_PART_ITEMS);
    lv_obj_set_style_text_color(s_kb, AMB_TEXT, LV_PART_ITEMS);
    lv_obj_set_style_radius(s_kb, 6, LV_PART_ITEMS);
    lv_obj_add_event_cb(s_kb, [](lv_event_t* e) {
        const lv_event_code_t c = lv_event_get_code(e);
        if (c == LV_EVENT_READY || c == LV_EVENT_CANCEL) lv_obj_set_hidden(s_kb, true);
    }, LV_EVENT_ALL, NULL);

    ensurePoll();
    lv_screen_load(scr);
    if (old) lv_obj_delete_async(old);
}

// ============================================================================
// Browse screens
// ============================================================================
enum PlexLvl : uint8_t { PL_LIBS, PL_MENU, PL_ARTISTS, PL_ALBUMS, PL_RECENT, PL_PLAYLISTS,
                         PL_ARTIST_ALBUMS, PL_TRACKS };

struct PlexLevel {
    uint8_t type;
    char    key[24];       // section key (menu), ratingKey (artist albums, tracks)
    char    section[24];   // library the level belongs to
    char    title[64];
};
#define PLEX_STACK_MAX 8
static PlexLevel s_stack[PLEX_STACK_MAX];
static int       s_depth = 0;

// Row payload, owned by the row button and freed when LVGL deletes it.
#define ACT_NAV 0xFF       // menu row: opens `lvl`
struct PlexRowRef {
    uint8_t kind;          // plex::Kind, or ACT_NAV
    uint8_t lvl;           // target level for ACT_NAV
    char    key[24];
    char    title[64];
    char    sub[48];
};

// Fetch hand-off. One fetch task at a time; a request made while one runs waits in
// s_pending (latest wins) and is started by the poll.
#define PLEX_ROW_CAP 50    // >= PLEX_PAGE_LIST and PLEX_PAGE_TRACKS
struct PlexReq { uint32_t gen; uint8_t type; char key[24]; char section[24]; int start; };
struct PlexRes {
    uint32_t gen;
    int      start;
    int      count;
    int      total;
    bool     ok;
    char     err[64];
    plex::Row* rows;       // PSRAM, PLEX_ROW_CAP entries, freed with the result
};

static QueueHandle_t   s_queue = nullptr;
static volatile bool   s_fetch_busy = false;
static PlexReq         s_pending;
static bool            s_pending_valid = false;
static uint32_t        s_gen = 0;                 // LVGL task only

static lv_obj_t* scr_plex_b     = nullptr;
static lv_obj_t* s_list         = nullptr;
static lv_obj_t* s_loading      = nullptr;
static lv_obj_t* s_more         = nullptr;
static lv_obj_t* s_status       = nullptr;
static int       s_shown        = 0;              // rows drawn on this level
static int       s_next_start   = 0;
static char      s_status_shown[64];

// Play hand-off (single flight).
struct PlexPlay { char ref[48]; bool replace; char title[64]; char sub[48]; };
static volatile bool s_play_busy = false;
static volatile int  s_play_done = 0;             // 1 = replace started, 2 = finished otherwise

static void buildBrowse();

static void rowRefDeleteCb(lv_event_t* e) {
    void* p = lv_obj_get_user_data((lv_obj_t*)lv_event_get_target(e));
    if (p) heap_caps_free(p);
}

static void fetchTask(void* arg) {
    PlexReq* rq = (PlexReq*)arg;
    PlexRes* res = (PlexRes*)heap_caps_calloc(1, sizeof(PlexRes), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    plex::Row* rows = (plex::Row*)heap_caps_calloc(PLEX_ROW_CAP, sizeof(plex::Row),
                                                   MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (res && rows) {
        res->gen = rq->gen;
        res->start = rq->start;
        res->rows = rows;
        char path[200];
        plex::Page page;
        bool ok = false;
        size_t n = 0;
        plex::Kind kind = plex::Kind::Album;
        switch (rq->type) {
            case PL_LIBS: {
                int cnt = 0;
                ok = plexFetchSections(rows, PLEX_ROW_CAP, &cnt);
                page.total = page.count = cnt;
                break;
            }
            case PL_ARTISTS:
                kind = plex::Kind::Artist;
                n = plex::pathArtists(rq->section, rq->start, PLEX_PAGE_LIST, path, sizeof(path));
                break;
            case PL_ALBUMS:
                n = plex::pathAlbums(rq->section, rq->start, PLEX_PAGE_LIST, path, sizeof(path));
                break;
            case PL_RECENT:
                n = plex::pathRecentlyAdded(rq->section, rq->start, PLEX_PAGE_LIST, path, sizeof(path));
                break;
            case PL_PLAYLISTS:
                kind = plex::Kind::Playlist;
                n = plex::pathPlaylists(rq->start, PLEX_PAGE_LIST, path, sizeof(path));
                break;
            case PL_ARTIST_ALBUMS:
            case PL_TRACKS:
                n = plex::pathChildren(rq->key, rq->start,
                                       rq->type == PL_TRACKS ? PLEX_PAGE_TRACKS : PLEX_PAGE_LIST,
                                       path, sizeof(path));
                break;
            default: break;
        }
        if (rq->type == PL_LIBS) {
            // fetched above
        } else if (n == 0) {
            snprintf(res->err, sizeof(res->err), "Bad request");
        } else if (rq->type == PL_TRACKS) {
            plex::Track* tr = (plex::Track*)heap_caps_calloc(PLEX_PAGE_TRACKS, sizeof(plex::Track),
                                                             MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (tr) {
                ok = plexFetchTracks(path, tr, PLEX_PAGE_TRACKS, page);
                for (int i = 0; ok && i < page.count && i < PLEX_ROW_CAP; i++) {
                    rows[i].kind = plex::Kind::Track;
                    snprintf(rows[i].key, sizeof(rows[i].key), "%s", tr[i].rk);
                    snprintf(rows[i].title, sizeof(rows[i].title), "%s", tr[i].title);
                    snprintf(rows[i].sub, sizeof(rows[i].sub), "%s", tr[i].artist);
                }
                heap_caps_free(tr);
            }
        } else {
            ok = plexFetchRows(path, kind, rows, PLEX_ROW_CAP, page);
        }
        res->ok = ok;
        res->count = ok ? page.count : 0;
        res->total = ok ? page.total : 0;
        if (!ok && !res->err[0]) plexStatus(res->err, sizeof(res->err));
        if (xQueueSend(s_queue, &res, pdMS_TO_TICKS(2000)) != pdTRUE) {
            heap_caps_free(rows);
            heap_caps_free(res);
        }
    } else {
        if (rows) heap_caps_free(rows);
        if (res) heap_caps_free(res);
    }
    delete rq;
    s_fetch_busy = false;
    vTaskDelete(NULL);
}

static void fetchLaunch(const PlexReq& req) {
    PlexReq* rq = new (std::nothrow) PlexReq(req);
    if (!rq) return;
    s_fetch_busy = true;
    // 10 KB internal-SRAM stack: HTTPClient plus the JSON parse.
    if (xTaskCreatePinnedToCore(fetchTask, "PlexFetch", 10240, rq, 1, NULL, 1) != pdPASS) {
        s_fetch_busy = false;
        delete rq;
    }
}

static void fetchRequest(const PlexLevel& lv, int start) {
    if (!s_queue) s_queue = xQueueCreate(2, sizeof(PlexRes*));
    if (!s_queue) return;
    PlexReq rq = {};
    rq.gen = s_gen;
    rq.type = lv.type;
    snprintf(rq.key, sizeof(rq.key), "%s", lv.key);
    snprintf(rq.section, sizeof(rq.section), "%s", lv.section);
    rq.start = start;
    ensurePoll();
    if (s_fetch_busy) { s_pending = rq; s_pending_valid = true; }
    else fetchLaunch(rq);
}

static void playTask(void* arg) {
    PlexPlay* p = (PlexPlay*)arg;
    const bool ok = plexPlayRef(p->ref, p->replace, p->title, p->sub);
    s_play_done = (ok && p->replace) ? 1 : 2;
    delete p;
    s_play_busy = false;
    vTaskDelete(NULL);
}

static void playAsync(plex::Kind kind, const char* key, bool replace, const char* title, const char* sub) {
    if (s_play_busy) return;
    PlexPlay* p = new (std::nothrow) PlexPlay();
    if (!p) return;
    if (!plex::makeRef(kind, key, p->ref, sizeof(p->ref))) { delete p; return; }
    p->replace = replace;
    snprintf(p->title, sizeof(p->title), "%s", title);
    snprintf(p->sub, sizeof(p->sub), "%s", sub);
    s_play_busy = true;
    s_play_done = 0;
    ensurePoll();
    if (xTaskCreatePinnedToCore(playTask, "PlexPlay", 10240, p, 1, NULL, 1) != pdPASS) {
        delete p;
        s_play_busy = false;
    }
}

static const char* iconFor(uint8_t kind) {
    switch (kind) {
        case (uint8_t)plex::Kind::Album:
        case (uint8_t)plex::Kind::Track:    return AMB_IC_MUSIC;
        case (uint8_t)plex::Kind::Playlist: return AMB_IC_QUEUE;
        default:                            return AMB_IC_FOLDER;
    }
}

static void pushLevel(uint8_t type, const char* key, const char* title) {
    if (s_depth >= PLEX_STACK_MAX) return;
    PlexLevel& lv = s_stack[s_depth];
    const char* section = s_depth > 0 ? s_stack[s_depth - 1].section : "";
    lv.type = type;
    snprintf(lv.key, sizeof(lv.key), "%s", key);
    snprintf(lv.title, sizeof(lv.title), "%s", title);
    // A library row carries the section key; deeper levels inherit it.
    snprintf(lv.section, sizeof(lv.section), "%s", type == PL_MENU ? key : section);
    s_depth++;
    buildBrowse();
}

static void rowClicked(lv_event_t* e) {
    const PlexRowRef* r = (const PlexRowRef*)lv_obj_get_user_data((lv_obj_t*)lv_event_get_target(e));
    if (!r) return;
    if (r->kind == ACT_NAV)                         { pushLevel(r->lvl, "", r->title); return; }
    switch ((plex::Kind)r->kind) {
        case plex::Kind::Section:  pushLevel(PL_MENU, r->key, r->title); break;
        case plex::Kind::Artist:   pushLevel(PL_ARTIST_ALBUMS, r->key, r->title); break;
        default: playAsync((plex::Kind)r->kind, r->key, true, r->title, r->sub); break;
    }
}

static void rowAddClicked(lv_event_t* e) {
    lv_obj_t* row = lv_obj_get_parent((lv_obj_t*)lv_event_get_target(e));
    const PlexRowRef* r = (const PlexRowRef*)lv_obj_get_user_data(row);
    if (r) playAsync((plex::Kind)r->kind, r->key, false, r->title, r->sub);
}

static void rowLongPressed(lv_event_t* e) {
    const PlexRowRef* r = (const PlexRowRef*)lv_obj_get_user_data((lv_obj_t*)lv_event_get_target(e));
    if (r && r->kind == (uint8_t)plex::Kind::Album) pushLevel(PL_TRACKS, r->key, r->title);
}

static void addRow(uint8_t kind, uint8_t lvl, const char* key, const char* title, const char* sub) {
    PlexRowRef* ref = (PlexRowRef*)heap_caps_calloc(1, sizeof(PlexRowRef), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!ref) return;
    ref->kind = kind;
    ref->lvl = lvl;
    snprintf(ref->key, sizeof(ref->key), "%s", key);
    snprintf(ref->title, sizeof(ref->title), "%s", title);
    snprintf(ref->sub, sizeof(ref->sub), "%s", sub);

    lv_obj_t* btn = lv_button_create(s_list);
    lv_obj_set_size(btn, lv_pct(100), SY(60));
    lv_obj_set_style_radius(btn, 10, 0);
    lv_obj_set_style_shadow_width(btn, 0, 0);
    lv_obj_set_style_bg_color(btn, AMB_CARD, 0);
    lv_obj_set_style_bg_color(btn, AMB_BORDER, LV_STATE_PRESSED);
    lv_obj_set_style_pad_all(btn, SMIN(8), 0);
    lv_obj_set_user_data(btn, ref);
    lv_obj_add_event_cb(btn, rowRefDeleteCb, LV_EVENT_DELETE, NULL);
    lv_obj_add_event_cb(btn, rowClicked, LV_EVENT_CLICKED, NULL);

    lv_obj_t* ico = lv_label_create(btn);
    lv_label_set_text(ico, iconFor(kind));
    lv_obj_set_style_text_color(ico, AMB_ACCENT, 0);
    lv_obj_set_style_text_font(ico, &font_icon_16, 0);
    lv_obj_align(ico, LV_ALIGN_LEFT_MID, SX(5), 0);

    const bool hasSub = sub && sub[0];
    lv_obj_t* t = ambOneLine(btn, &font_text_16, AMB_TEXT, title, 400);
    lv_obj_align(t, LV_ALIGN_LEFT_MID, SX(40), hasSub ? SY(-10) : 0);
    if (hasSub) {
        lv_obj_t* s = ambOneLine(btn, &font_text_12, AMB_TEXT3, sub, 400);
        lv_obj_align(s, LV_ALIGN_LEFT_MID, SX(40), SY(11));
    }

    const bool playable = kind == (uint8_t)plex::Kind::Album || kind == (uint8_t)plex::Kind::Track ||
                          kind == (uint8_t)plex::Kind::Playlist;
    if (playable) {
        lv_obj_t* add = lv_button_create(btn);
        lv_obj_set_size(add, SMIN(44), SMIN(44));
        lv_obj_align(add, LV_ALIGN_RIGHT_MID, 0, 0);
        lv_obj_set_style_radius(add, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(add, AMB_RAISED, 0);
        lv_obj_set_style_shadow_width(add, 0, 0);
        lv_obj_set_ext_click_area(add, 4);
        lv_obj_add_event_cb(add, rowAddClicked, LV_EVENT_CLICKED, NULL);
        lv_obj_t* pl = lv_label_create(add);
        lv_label_set_text(pl, AMB_IC_PLUS);
        lv_obj_set_style_text_color(pl, AMB_ACCENT, 0);
        lv_obj_set_style_text_font(pl, &font_icon_16, 0);
        lv_obj_center(pl);
    }
    if (kind == (uint8_t)plex::Kind::Album) lv_obj_add_event_cb(btn, rowLongPressed, LV_EVENT_LONG_PRESSED, NULL);
}

static void addNote(const char* text) {
    lv_obj_t* l = lv_label_create(s_list);
    lv_label_set_text(l, text);
    lv_obj_set_style_text_color(l, AMB_TEXT3, 0);
    lv_obj_set_style_text_font(l, &font_text_16, 0);
}

static void removeLoading() {
    if (s_loading) { lv_obj_delete(s_loading); s_loading = nullptr; }
}

static void loadMoreClicked(lv_event_t*) {
    if (!s_list || s_loading || s_depth == 0) return;
    if (s_more) { lv_obj_delete(s_more); s_more = nullptr; }
    s_loading = lv_label_create(s_list);
    lv_label_set_text(s_loading, "Loading...");
    lv_obj_set_style_text_color(s_loading, AMB_TEXT3, 0);
    lv_obj_set_style_text_font(s_loading, &font_text_16, 0);
    fetchRequest(s_stack[s_depth - 1], s_next_start);
}

static void renderResult(PlexRes* res) {
    removeLoading();
    if (!res->ok) {
        addNote(res->err[0] ? res->err : "Could not load the list");
        return;
    }
    const PlexLevel& lv = s_stack[s_depth - 1];

    // A single music library goes straight to its menu instead of a one-row list.
    if (lv.type == PL_LIBS && res->count == 1 && res->start == 0) {
        PlexLevel& top = s_stack[s_depth - 1];
        top.type = PL_MENU;
        snprintf(top.section, sizeof(top.section), "%s", res->rows[0].key);
        snprintf(top.key, sizeof(top.key), "%s", res->rows[0].key);
        snprintf(top.title, sizeof(top.title), "%s", res->rows[0].title);
        buildBrowse();
        return;
    }
    if (res->count == 0 && res->start == 0) {
        addNote(lv.type == PL_LIBS ? "No music libraries found" : "Nothing here");
        return;
    }
    for (int i = 0; i < res->count; i++) {
        const plex::Row& r = res->rows[i];
        addRow((uint8_t)r.kind, 0, r.key, r.title, r.sub);
    }
    s_shown += res->count;
    s_next_start = res->start + res->count;
    if (res->count > 0 && s_next_start < res->total) {
        s_more = lv_button_create(s_list);
        lv_obj_set_size(s_more, lv_pct(100), SY(50));
        lv_obj_set_style_radius(s_more, 10, 0);
        lv_obj_set_style_shadow_width(s_more, 0, 0);
        lv_obj_set_style_bg_color(s_more, AMB_RAISED, 0);
        lv_obj_add_event_cb(s_more, loadMoreClicked, LV_EVENT_CLICKED, NULL);
        lv_obj_t* l = lv_label_create(s_more);
        lv_label_set_text_fmt(l, "Load more (%d of %d)", s_shown, res->total);
        lv_obj_set_style_text_color(l, AMB_ACCENT, 0);
        lv_obj_set_style_text_font(l, &font_text_16, 0);
        lv_obj_center(l);
    }
}

static void plexUiPoll(lv_timer_t*) {
    // Test connection result.
    if (s_test_ready) {
        __sync_synchronize();
        s_test_ready = false;
        setResult(s_test_text);
    }
    // Fetch results; a page for a screen the user has left is dropped.
    PlexRes* res = nullptr;
    while (s_queue && xQueueReceive(s_queue, &res, 0) == pdTRUE) {
        if (res->gen == s_gen && s_list && s_depth > 0) renderResult(res);
        heap_caps_free(res->rows);
        heap_caps_free(res);
    }
    if (s_pending_valid && !s_fetch_busy) {
        s_pending_valid = false;
        if (s_pending.gen == s_gen) fetchLaunch(s_pending);
    }
    // A play started from this screen: leave for the player once the speaker took it.
    if (s_play_done) {
        const int d = s_play_done;
        s_play_done = 0;
        if (d == 1 && scr_plex_b && lv_screen_active() == scr_plex_b) lv_screen_load(scr_main);
    }
    // Status line (Working, Playing ..., errors) from the client.
    if (s_status && lv_screen_active() == scr_plex_b) {
        char st[64] = {0};
        const PlexState ps = plexStatus(st, sizeof(st));
        const char* shown = ps == PlexState::Idle ? "" : st;
        if (strcmp(shown, s_status_shown) != 0) {
            snprintf(s_status_shown, sizeof(s_status_shown), "%s", shown);
            lv_label_set_text(s_status, shown);
        }
    }
}

static void backClicked(lv_event_t*) {
    if (s_depth > 1) { s_depth--; buildBrowse(); }
    else             { s_depth = 0; lv_screen_load(scr_sources); }
}

static void buildBrowse() {
    lv_obj_t* old = scr_plex_b;
    s_gen++;                                     // drop pages fetched for the old screen
    s_pending_valid = false;
    s_shown = 0;
    s_next_start = 0;
    s_loading = s_more = nullptr;
    s_status_shown[0] = 0;
    const PlexLevel lv = s_stack[s_depth - 1];

    lv_obj_t* scr = lv_obj_create(NULL);
    scr_plex_b = scr;
    lv_obj_set_style_bg_color(scr, AMB_BG, 0);
    lv_obj_add_event_cb(scr, [](lv_event_t* e) {
        if ((lv_obj_t*)lv_event_get_target(e) != scr_plex_b) return;   // a replaced screen
        s_list = s_status = s_loading = s_more = nullptr;
        scr_plex_b = nullptr;
    }, LV_EVENT_DELETE, NULL);

    lv_obj_t* content = createSettingsSidebar(scr, 3);   // Sources is index 3
    lv_obj_set_scrollable(content, false);

    lv_obj_t* back = lv_button_create(content);
    lv_obj_set_size(back, SMIN(38), SMIN(38));
    lv_obj_set_pos(back, 0, 0);
    lv_obj_set_style_radius(back, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(back, AMB_ON_ACCENT, 0);
    lv_obj_set_style_bg_opa(back, LV_OPA_20, 0);
    lv_obj_set_style_border_width(back, 1, 0);
    lv_obj_set_style_border_color(back, AMB_TEXT, 0);
    lv_obj_set_style_border_opa(back, LV_OPA_40, 0);
    lv_obj_set_style_shadow_width(back, 0, 0);
    lv_obj_set_ext_click_area(back, 8);
    lv_obj_add_event_cb(back, backClicked, LV_EVENT_CLICKED, NULL);
    lv_obj_t* bi = lv_label_create(back);
    lv_label_set_text(bi, MDI_ARROW_LEFT);
    lv_obj_set_style_text_color(bi, AMB_TEXT, 0);
    lv_obj_set_style_text_font(bi, &font_icon_24, 0);
    lv_obj_center(bi);

    // Breadcrumb: the levels above this one, ASCII '>' as in the Sonos browse screen.
    char trail[160] = {0};
    for (int i = 0; i < s_depth - 1; i++) {
        if (trail[0]) strlcat(trail, " > ", sizeof(trail));
        strlcat(trail, s_stack[i].title, sizeof(trail));
    }
    const bool nested = trail[0] != 0;
    if (nested) {
        lv_obj_t* tr = ambOneLine(content, &font_text_12, AMB_TEXT3, trail, 520);
        lv_obj_set_pos(tr, SX(48), SY(2));
    }
    lv_obj_t* title = ambOneLine(content, &font_text_24, AMB_TEXT,
                                 s_depth == 1 && lv.type == PL_LIBS ? "Plex" : lv.title, 520);
    lv_obj_set_pos(title, SX(48), nested ? SY(18) : SY(4));

    s_status = ambOneLine(content, &font_text_12, AMB_ACCENT, "", 520);
    lv_obj_set_pos(s_status, 0, SY(50));

    s_list = lv_obj_create(content);
    lv_obj_set_pos(s_list, 0, SY(68));
    lv_obj_set_size(s_list, lv_pct(100), SETTINGS_LIST_H(68));
    lv_obj_set_style_bg_color(s_list, AMB_PANEL, 0);
    lv_obj_set_style_border_width(s_list, 0, 0);
    lv_obj_set_style_pad_all(s_list, 0, 0);
    lv_obj_set_flex_flow(s_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(s_list, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(s_list, SY(10), 0);

    if (lv.type == PL_MENU) {
        addRow(ACT_NAV, PL_ARTISTS,   "", "Artists", "");
        addRow(ACT_NAV, PL_ALBUMS,    "", "Albums", "");
        addRow(ACT_NAV, PL_RECENT,    "", "Recently added", "");
        addRow(ACT_NAV, PL_PLAYLISTS, "", "Playlists", "");
    } else {
        s_loading = lv_label_create(s_list);
        lv_label_set_text(s_loading, "Loading...");
        lv_obj_set_style_text_color(s_loading, AMB_TEXT3, 0);
        lv_obj_set_style_text_font(s_loading, &font_text_16, 0);
        fetchRequest(lv, 0);
    }

    lv_screen_load(scr);
    if (old) lv_obj_delete_async(old);
}

void openPlexRoot(void) {
    s_depth = 0;
    pushLevel(PL_LIBS, "", "Plex");
}

#include "doser_listener.h"

#include <Arduino.h>
#include <IPAddress.h>
#include <esp_now.h>
#include <esp_random.h>
#include <mbedtls/md.h>
#include <string.h>

#include "../net/network.h"
#include "wifi_secret.h"

namespace doser {

namespace {

uint8_t s_key[32];
Stats s_stats = {};
Node s_node = {};
Catalog s_cat = {};
constexpr time_t UTC_VALID_MIN = 1735689600;  // 2025-01-01
uint32_t s_bootId = 0;
uint32_t s_lastSeq = 0;
uint32_t s_ownBootId = 0;   // our request frames
uint32_t s_txSeq = 0;
uint32_t s_lastNotesReqMs = 0;
uint32_t s_lastParamsReqMs = 0;
uint32_t s_nonce = 0;       // node's current cmd_nonce (latest status or ACK)
Command s_cmd = {};
bool s_notesLogged = false;   // catalog completion logged once per revision
bool s_paramsLogged = false;

constexpr uint8_t ALL_NOTE_PAGES = (1u << NOTE_PAGES) - 1;
constexpr uint8_t ALL_PARAM_PAGES = (1u << PARAM_PAGES) - 1;

bool sendFrame(const uint8_t* mac, FrameType type, const void* body, size_t bodyLen) {
    uint8_t buf[FRAME_MAX];
    FrameHdr h = {FRAME_MAGIC, FRAME_VERSION, (uint8_t)type, s_ownBootId, ++s_txSeq};
    size_t n = sizeof(h) + bodyLen;
    if (n + TAG_LEN > sizeof(buf)) return false;
    memcpy(buf, &h, sizeof(h));
    memcpy(buf + sizeof(h), body, bodyLen);
    uint8_t full[32];
    mbedtls_md_hmac(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), s_key, sizeof(s_key), buf, n, full);
    memcpy(buf + n, full, TAG_LEN);
    if (esp_now_send(mac, buf, n + TAG_LEN) != ESP_OK) {
        s_stats.txFail++;
        return false;
    }
    if (type == FT_CMD) s_stats.txCmd++;
    else s_stats.txReq++;
    return true;
}

bool ensurePeer(const uint8_t* mac) {
    if (esp_now_is_peer_exist(mac)) return true;
    esp_now_peer_info_t p = {};
    memcpy(p.peer_addr, mac, 6);
    p.channel = 0;
    p.ifidx = WIFI_IF_STA;
    p.encrypt = false;
    return esp_now_add_peer(&p) == ESP_OK;
}

bool tagOk(const uint8_t* data, size_t len, const uint8_t* tag) {
    uint8_t full[32];
    mbedtls_md_hmac(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), s_key, sizeof(s_key), data, len, full);
    uint8_t diff = 0;
    for (size_t i = 0; i < TAG_LEN; i++) diff |= full[i] ^ tag[i];
    return diff == 0;
}

const char* stateName(uint8_t s) {
    switch (s) {
        case DS_RUNNING: return "Pracuje";
        case DS_STOPPED: return "Wstrzymany";
        case DS_HALTED: return "Zatrzymany";
        default: return "?";
    }
}

const char* critName(uint8_t e) {
    switch (e) {
        case CE_NONE: return "-";
        case CE_PUMP_TIMEOUT: return "PUMP_TIMEOUT";
        case CE_FRAM: return "FRAM";
        case CE_RTC: return "RTC";
        default: return "UNKNOWN";
    }
}

// Fields worth a log line when they change (no clock, countdown or next dose)
bool sameKey(const StatusBody& a, const StatusBody& b) {
    if (a.state != b.state || a.crit_error != b.crit_error || a.crit_channel != b.crit_channel ||
        a.hw_fault != b.hw_fault || a.active_channel != b.active_channel || a.notes_rev != b.notes_rev ||
        a.params_rev != b.params_rev)
        return false;
    for (uint8_t i = 0; i < CHANNELS; i++) {
        const ChStatus& x = a.ch[i];
        const ChStatus& y = b.ch[i];
        if (x.flags != y.flags || x.note_idx != y.note_idx || x.done != y.done || x.planned != y.planned ||
            x.failed != y.failed || x.today_x10 != y.today_x10 || x.daily_x10 != y.daily_x10)
            return false;
    }
    return true;
}

void fmtTime(uint32_t utc, char* out, size_t len) {
    if (!utc) {
        snprintf(out, len, "-");
        return;
    }
    time_t t = utc;
    struct tm lt;
    localtime_r(&t, &lt);
    time_t nowT = time(nullptr);
    int days = -1;   // local calendar days from today
    for (int d = 0; d <= 7 && nowT >= UTC_VALID_MIN; d++) {
        time_t probe = nowT + (time_t)d * 86400;
        struct tm ln;
        localtime_r(&probe, &ln);
        if (ln.tm_year == lt.tm_year && ln.tm_yday == lt.tm_yday) {
            days = d;
            break;
        }
    }
    if (days < 0) snprintf(out, len, "%02d.%02d %02d:%02d", lt.tm_mday, lt.tm_mon + 1, lt.tm_hour, lt.tm_min);
    else if (days == 0) snprintf(out, len, "%02d:%02d", lt.tm_hour, lt.tm_min);
    else if (days == 1) snprintf(out, len, "jutro %02d:%02d", lt.tm_hour, lt.tm_min);
    else snprintf(out, len, "+%dd %02d:%02d", days, lt.tm_hour, lt.tm_min);
}

void logStatus(const Node& n) {
    const StatusBody& s = n.st;
    Serial.printf("Doser: %.32s %s crit %s ch %u hw 0x%02X | active %d (ev %u, %u s) | notes rev %u params rev %u"
                  " | fw %.12s rssi %d\n",
                  s.name, stateName(s.state), critName(s.crit_error), s.crit_channel, s.hw_fault,
                  s.active_channel == 0xFF ? -1 : s.active_channel, s.active_event_hour, s.active_left_s, s.notes_rev,
                  s.params_rev, s.fw, n.rssi);
}

void logChannels(const Node& n) {
    for (uint8_t i = 0; i < CHANNELS; i++) {
        const ChStatus& c = n.st.ch[i];
        char next[24];
        fmtTime(c.next_utc, next, sizeof(next));
        const char* name = channelName(i);
        const char* unit = (c.flags & CF_DURATION) ? "s" : "ml";
        Serial.printf("  CH%u %-20s %s%s%s | %.1f / %.1f %s | %u/%u fail %u | next %s\n", i + 1, name ? name : "(bez nazwy)",
                      (c.flags & CF_ENABLED) ? "on" : "off", (c.flags & CF_VALID) ? "" : " niepoprawny",
                      (c.flags & CF_DOSING_DAY) ? "" : " dzień wolny", c.today_x10 / 10.0f, c.daily_x10 / 10.0f, unit,
                      c.done, c.planned, c.failed, next);
    }
}

void logParams() {
    for (uint8_t i = 0; i < PARAM_SLOTS; i++) {
        const ParamEntry& p = s_cat.params[i];
        if (!(p.flags & PF_USED)) continue;
        char when[24];
        fmtTime((p.flags & PF_HAS_LAST) ? p.last_utc : 0, when, sizeof(when));
        Serial.printf("  P%u %.20s [%.8s]: ", i, p.name, p.unit);
        if (p.flags & PF_HAS_LAST) Serial.printf("%.2f (%s)", p.last, when);
        else Serial.print("-");
        if (p.flags & PF_HAS_PREV) Serial.printf(", poprzednio %.2f", p.prev);
        Serial.println();
    }
}

void transmit() {
    s_cmd.tries++;
    s_cmd.lastMs = millis();
    sendFrame(s_node.mac, FT_CMD, &s_cmd.body, sizeof(s_cmd.body));
}

// Start a command with the given body (cmd_id / nonce already set)
bool start(const CmdBody& b, bool preempt) {
    if (!s_stats.enabled || !online() || !ensurePeer(s_node.mac)) return false;
    if (s_cmd.state == CmdState::Waiting && !preempt) return false;
    if (s_cmd.state == CmdState::Waiting) {  // replaced: counts as finished without ACK
        s_cmd.finished++;
        Serial.printf("Doser: command %s replaced by %s\n", cmdName(s_cmd.body.cmd), cmdName(b.cmd));
    }
    s_cmd.state = CmdState::Waiting;
    s_cmd.body = b;
    s_cmd.tries = 0;
    s_cmd.ack = {};
    transmit();
    Serial.printf("Doser: command %s tmpl %u value %.3f sent (id %08lX)\n", cmdName(b.cmd), b.tmpl, b.value,
                  (unsigned long)b.cmd_id);
    return true;
}

uint32_t newCmdId() {
    uint32_t id;
    do id = esp_random();
    while (id == 0 || id == s_cmd.body.cmd_id);
    return id;
}

void onAck(const uint8_t* body, size_t blen) {
    if (blen < sizeof(AckBody)) return;
    AckBody a;
    memcpy(&a, body, sizeof(a));
    s_nonce = a.cmd_nonce;
    if (s_cmd.state != CmdState::Waiting || a.cmd_id != s_cmd.body.cmd_id) return;  // late repeat
    s_cmd.state = CmdState::Acked;
    s_cmd.ack = a;
    s_cmd.finished++;
    Serial.printf("Doser: ACK %s: %s, state %s%s, params rev %u (after %u tries)\n", cmdName(a.cmd), ackName(a.result),
                  stateName(a.state), (a.flags & SF_STOPPED) ? " (STOP)" : "", a.params_rev, s_cmd.tries);
}

void onCatalog(const uint8_t* body, size_t blen) {
    if (blen < sizeof(CatalogHdr)) {
        s_stats.rxBadFormat++;
        return;
    }
    CatalogHdr h;
    memcpy(&h, body, sizeof(h));
    const uint8_t* e = body + sizeof(h);
    if (h.part == CAT_NOTES && h.pages == NOTE_PAGES && h.page < NOTE_PAGES && h.count == NOTES_PER_PAGE &&
        blen >= sizeof(h) + NOTES_PER_PAGE * sizeof(NoteEntry)) {
        for (uint8_t i = 0; i < NOTES_PER_PAGE; i++) {
            NoteEntry& n = s_cat.notes[h.page * NOTES_PER_PAGE + i];
            memcpy(&n, e + i * sizeof(NoteEntry), sizeof(NoteEntry));
            n.text[NOTE_TEXT_LEN - 1] = '\0';
        }
        s_cat.notePageRev[h.page] = h.rev;
        s_cat.notePagesHave |= 1u << h.page;
    } else if (h.part == CAT_PARAMS && h.pages == PARAM_PAGES && h.page < PARAM_PAGES && h.count == PARAMS_PER_PAGE &&
               blen >= sizeof(h) + PARAMS_PER_PAGE * sizeof(ParamEntry)) {
        for (uint8_t i = 0; i < PARAMS_PER_PAGE; i++) {
            ParamEntry& p = s_cat.params[h.page * PARAMS_PER_PAGE + i];
            memcpy(&p, e + i * sizeof(ParamEntry), sizeof(ParamEntry));
            p.name[sizeof(p.name) - 1] = '\0';
            p.unit[sizeof(p.unit) - 1] = '\0';
        }
        s_cat.paramPageRev[h.page] = h.rev;
        s_cat.paramPagesHave |= 1u << h.page;
    } else {
        s_stats.rxBadFormat++;
        return;
    }
    s_stats.rxCatalog++;
}

bool pagesCurrent(uint8_t have, uint8_t all, const uint16_t* revs, uint8_t pages, uint16_t rev) {
    if (have != all) return false;
    for (uint8_t i = 0; i < pages; i++)
        if (revs[i] != rev) return false;
    return true;
}

void request(CatalogPart part) {
    if (!ensurePeer(s_node.mac)) return;
    CatalogReq r = {(uint8_t)part, 0xFF};
    sendFrame(s_node.mac, FT_CATALOG_REQ, &r, sizeof(r));
}

}  // namespace

void begin() {
    if (WIFI_PASSWORD[0] == '\0') {
        Serial.println("Doser: no Wi-Fi password in this build — listener disabled");
        return;
    }
    mbedtls_md_context_t ctx;
    mbedtls_md_init(&ctx);
    mbedtls_md_setup(&ctx, mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), 0);
    mbedtls_md_starts(&ctx);
    mbedtls_md_update(&ctx, (const uint8_t*)KEY_CONTEXT, strlen(KEY_CONTEXT));
    mbedtls_md_update(&ctx, (const uint8_t*)WIFI_PASSWORD, strlen(WIFI_PASSWORD));
    mbedtls_md_finish(&ctx, s_key);
    mbedtls_md_free(&ctx);
    s_ownBootId = esp_random();
    s_stats.enabled = true;
}

void update() {
    if (s_cmd.state == CmdState::Waiting && millis() - s_cmd.lastMs >= CMD_RETRY_MS) {
        if (s_cmd.tries >= CMD_RETRIES) {
            s_cmd.state = CmdState::NoAck;
            s_cmd.finished++;
            Serial.printf("Doser: command %s — no ACK after %u tries\n", cmdName(s_cmd.body.cmd), s_cmd.tries);
        } else {
            transmit();
        }
    }
    if (!s_stats.enabled || !online()) return;
    uint32_t now = millis();
    if (!notesCurrent()) {
        s_notesLogged = false;
        if (now - s_lastNotesReqMs >= CATALOG_RETRY_MS) {
            s_lastNotesReqMs = now;
            request(CAT_NOTES);
        }
    } else if (!s_notesLogged) {
        s_notesLogged = true;
        Serial.printf("Doser: channel names (notes rev %u)\n", s_node.st.notes_rev);
        logChannels(s_node);
    }
    if (!paramsCurrent()) {
        s_paramsLogged = false;
        if (now - s_lastParamsReqMs >= CATALOG_RETRY_MS) {
            s_lastParamsReqMs = now;
            request(CAT_PARAMS);
        }
    } else if (!s_paramsLogged) {
        s_paramsLogged = true;
        Serial.printf("Doser: tracker (params rev %u)\n", s_node.st.params_rev);
        logParams();
    }
}

void handleFrame(const uint8_t* mac, int8_t rssi, const uint8_t* data, size_t len) {
    if (!s_stats.enabled) return;
    if (len < sizeof(FrameHdr) + TAG_LEN) {
        s_stats.rxBadFormat++;
        return;
    }
    size_t n = len - TAG_LEN;
    FrameHdr h;
    memcpy(&h, data, sizeof(h));
    if (h.magic != FRAME_MAGIC || h.version != FRAME_VERSION) {
        s_stats.rxBadFormat++;
        return;
    }
    if (!tagOk(data, n, data + n)) {
        s_stats.rxBadTag++;
        return;
    }
    bool sameSender = s_node.have && memcmp(s_node.mac, mac, 6) == 0;
    if (sameSender && h.boot_id == s_bootId && h.seq <= s_lastSeq) {
        s_stats.rxReplay++;
        return;
    }
    s_bootId = h.boot_id;
    s_lastSeq = h.seq;
    s_stats.rxOk++;

    if (h.type == FT_CATALOG) {
        onCatalog(data + sizeof(h), n - sizeof(h));
        return;
    }
    if (h.type == FT_ACK) {
        onAck(data + sizeof(h), n - sizeof(h));
        return;
    }
    if (h.type != FT_STATUS || n - sizeof(h) < sizeof(StatusBody)) return;
    StatusBody b;
    memcpy(&b, data + sizeof(h), sizeof(b));
    b.name[sizeof(b.name) - 1] = '\0';
    b.fw[sizeof(b.fw) - 1] = '\0';

    bool changed = !s_node.have || !sameKey(b, s_node.st);
    memcpy(s_node.mac, mac, 6);
    s_node.st = b;
    s_nonce = b.cmd_nonce;
    s_node.lastMs = millis();
    s_node.lastUtc = net::timeValid() || time(nullptr) >= UTC_VALID_MIN ? time(nullptr) : 0;
    s_node.count++;
    s_node.rssi = rssi;
    s_node.have = true;
    if (changed) logStatus(s_node);
}

bool sendCommand(uint8_t cmd, uint8_t tmpl, float value) {
    CmdBody b = {};
    b.cmd_id = newCmdId();
    b.cmd_nonce = s_nonce;
    b.cmd = cmd;
    b.tmpl = tmpl;
    b.value = value;
    return start(b, cmd == CMD_STOP);
}

bool testRepeatLast() {
    if (!s_cmd.body.cmd_id) return false;
    return start(s_cmd.body, false);
}

bool testStaleNonce() {
    if (!s_cmd.body.cmd_id) return false;
    CmdBody b = s_cmd.body;
    b.cmd_id = newCmdId();
    return start(b, false);
}

const Command& command() { return s_cmd; }

const char* cmdName(uint8_t c) {
    switch (c) {
        case CMD_STOP: return "STOP";
        case CMD_RESUME: return "RESUME";
        case CMD_PARAM_ADD: return "PARAM_ADD";
        default: return "?";
    }
}

const char* ackName(uint8_t r) {
    switch (r) {
        case ACK_OK: return "OK";
        case ACK_HALTED: return "HALTED";
        case ACK_BAD_SLOT: return "BAD_SLOT";
        case ACK_BAD_VALUE: return "BAD_VALUE";
        case ACK_FRAM_ERROR: return "FRAM_ERROR";
        case ACK_BUSY: return "BUSY";
        case ACK_STALE_NONCE: return "STALE_NONCE";
        case ACK_BAD_CMD: return "BAD_CMD";
        default: return "?";
    }
}

const Node& node() { return s_node; }
bool online() { return s_node.have && millis() - s_node.lastMs < OFFLINE_MS; }
const Catalog& catalog() { return s_cat; }

bool notesCurrent() {
    return s_node.have &&
           pagesCurrent(s_cat.notePagesHave, ALL_NOTE_PAGES, s_cat.notePageRev, NOTE_PAGES, s_node.st.notes_rev);
}

bool paramsCurrent() {
    return s_node.have &&
           pagesCurrent(s_cat.paramPagesHave, ALL_PARAM_PAGES, s_cat.paramPageRev, PARAM_PAGES, s_node.st.params_rev);
}

const char* channelName(uint8_t ch) {
    if (!s_node.have || ch >= CHANNELS) return nullptr;
    uint8_t idx = s_node.st.ch[ch].note_idx;
    if (idx >= NOTE_SLOTS || !(s_cat.notePagesHave & (1u << (idx / NOTES_PER_PAGE)))) return nullptr;
    const char* t = s_cat.notes[idx].text;
    return t[0] ? t : nullptr;
}

const Stats& stats() { return s_stats; }

void printStatus() {
    Serial.printf("Doser: rx ok %lu, bad format %lu, bad HMAC %lu, replay %lu, catalog pages %lu; tx req %lu, cmd %lu, fail %lu\n",
                  (unsigned long)s_stats.rxOk, (unsigned long)s_stats.rxBadFormat, (unsigned long)s_stats.rxBadTag,
                  (unsigned long)s_stats.rxReplay, (unsigned long)s_stats.rxCatalog, (unsigned long)s_stats.txReq, (unsigned long)s_stats.txCmd,
                  (unsigned long)s_stats.txFail);
    if (!s_node.have) {
        Serial.println("Doser: no status yet");
        return;
    }
    Serial.printf("Doser: %02X:%02X:%02X:%02X:%02X:%02X %s, status #%lu %lu s ago, utc %lu; catalog notes %s, params %s\n",
                  s_node.mac[0], s_node.mac[1], s_node.mac[2], s_node.mac[3], s_node.mac[4], s_node.mac[5],
                  IPAddress(s_node.st.ip).toString().c_str(), (unsigned long)s_node.count,
                  (unsigned long)((millis() - s_node.lastMs) / 1000), (unsigned long)s_node.st.utc,
                  notesCurrent() ? "ok" : "incomplete", paramsCurrent() ? "ok" : "incomplete");
    logStatus(s_node);
    logChannels(s_node);
    logParams();
}

}  // namespace doser

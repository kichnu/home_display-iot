#include "panel_model.h"

#include <Arduino.h>
#include <stdio.h>
#include <string.h>

#include <algorithm>

#include "gui/gui.h"
#include "doser/doser_listener.h"
#include "lamps/lamp_control.h"
#include "lamps/lamp_listener.h"
#include "net/network.h"
#include "thermo/thermo_listener.h"
#include "topoff/topoff_listener.h"
#include "version.h"

using namespace gui;

namespace app {

namespace {

constexpr uint32_t REBUILD_MS = 500;
constexpr uint32_t WIFI_GRACE_MS = 30000;   // first connection after boot is not an alarm
constexpr uint32_t LAMPS_GRACE_MS = 60000;  // heartbeats every 15 s: no lamp after 60 s = alarm
constexpr uint32_t TIME_GRACE_MS = 120000;
constexpr uint32_t TOPOFF_GRACE_MS = 60000;  // status every 5 s: none after 60 s = alarm
constexpr uint32_t THERMO_GRACE_MS = 60000;  // as the top-off node
constexpr uint32_t DOSER_GRACE_MS = 60000;   // as the top-off node
// After the last ACK the GUI stays "pending" until the heartbeats show the new state (no mismatch
// flash in between), at most this long
constexpr uint32_t CONFIRM_MS = 4000;

static_assert(gui::MAX_LAMPS == lamps::MAX_LAMPS, "lamp slots map 1:1");
static_assert((int)gui::MODE_AUTO == (int)lamps::MODE_PROGRAM && (int)gui::MODE_TEST == (int)lamps::MODE_TEST &&
                  (int)gui::MODE_NIGHT == (int)lamps::MODE_NIGHT,
              "GUI mode values = protocol values");
static_assert(LAMP_FLAG_ORPHAN == lamps::HB_FLAG_ORPHAN && LAMP_FLAG_FRAM == lamps::HB_FLAG_FRAM_FAIL &&
                  LAMP_FLAG_RTC == lamps::HB_FLAG_RTC_FAIL,
              "GUI lamp flags = heartbeat flags");
static_assert(TOPOFF_AL_LOW_RESERVOIR == topoff::AL_LOW_RESERVOIR && TOPOFF_AL_DAILY_LIMIT == topoff::AL_DAILY_LIMIT &&
                  TOPOFF_AL_RATE_ANOMALY == topoff::AL_RATE_ANOMALY && TOPOFF_AL_NO_TOPOFF == topoff::AL_NO_TOPOFF &&
                  TOPOFF_AL_HW_FAULT == topoff::AL_HW_FAULT && TOPOFF_AL_RESERVE_LOW == topoff::AL_RESERVE_LOW &&
                  TOPOFF_AL_LEVEL_NO_READING == topoff::AL_LEVEL_NO_READING &&
                  TOPOFF_AL_LEVEL_SENSOR_FAULT == topoff::AL_LEVEL_SENSOR_FAULT &&
                  TOPOFF_AL_UNCALIBRATED == topoff::AL_UNCALIBRATED,
              "GUI top-off alarm bits = protocol bits");
static_assert((int)TS_OK == (int)topoff::NS_OK && (int)TS_WARNING == (int)topoff::NS_WARNING &&
                  (int)TS_ALARM == (int)topoff::NS_ALARM && (int)TS_FAULT == (int)topoff::NS_FAULT &&
                  (int)TS_SERVICE == (int)topoff::NS_SERVICE,
              "GUI top-off status = protocol status");
static_assert(THERMO_AL_TEMP_LOW == thermo::AL_TEMP_LOW && THERMO_AL_TEMP_HIGH == thermo::AL_TEMP_HIGH &&
                  THERMO_AL_TREND == thermo::AL_TREND && THERMO_AL_SENSOR_FAULT == thermo::AL_SENSOR_FAULT &&
                  THERMO_AL_HW_FAULT == thermo::AL_HW_FAULT,
              "GUI thermostat alarm bits = protocol bits");
static_assert((int)TS_OK == (int)thermo::NS_OK && (int)TS_WARNING == (int)thermo::NS_WARNING &&
                  (int)TS_ALARM == (int)thermo::NS_ALARM && (int)TS_FAULT == (int)thermo::NS_FAULT &&
                  (int)TS_SERVICE == (int)thermo::NS_SERVICE,
              "GUI thermostat status = protocol status");
static_assert((int)TH_IDLE == (int)thermo::AS_IDLE && (int)TH_HEATING == (int)thermo::AS_HEATING &&
                  (int)TH_COOLING == (int)thermo::AS_COOLING && (int)TH_ALARM_LOW == (int)thermo::AS_ALARM_LOW &&
                  (int)TH_ALARM_HIGH == (int)thermo::AS_ALARM_HIGH &&
                  (int)TH_SENSOR_FAULT == (int)thermo::AS_SENSOR_FAULT && (int)TH_TREND == (int)thermo::AS_TREND_ALARM,
              "GUI thermostat state = protocol state");
static_assert((int)DZ_RUNNING == (int)doser::DS_RUNNING && (int)DZ_STOPPED == (int)doser::DS_STOPPED &&
                  (int)DZ_HALTED == (int)doser::DS_HALTED,
              "GUI doser state = protocol state");
static_assert((int)DZ_CRIT_NONE == (int)doser::CE_NONE && (int)DZ_CRIT_PUMP_TIMEOUT == (int)doser::CE_PUMP_TIMEOUT &&
                  (int)DZ_CRIT_FRAM == (int)doser::CE_FRAM && (int)DZ_CRIT_RTC == (int)doser::CE_RTC,
              "GUI doser critical error = protocol value");
static_assert(DOSER_CHANNELS == doser::CHANNELS && DOSER_PARAMS == doser::PARAM_SLOTS, "doser slots map 1:1");

// Alarm "since" per condition: per lamp slot, and for the group / panel
enum LampAlarm { LA_OFFLINE, LA_FRAM, LA_RTC, LA_ORPHAN, LA_COUNT };
enum PanelAlarm { PA_MISMATCH, PA_NO_LAMPS, PA_WIFI, PA_TIME, PA_TOPOFF_OFFLINE, PA_TOPOFF_NONE, PA_THERMO_OFFLINE,
                  PA_THERMO_NONE, PA_DOSER_OFFLINE, PA_DOSER_NONE, PA_DOSER_CRIT, PA_COUNT };
time_t s_lampSince[lamps::MAX_LAMPS][LA_COUNT];
time_t s_panelSince[PA_COUNT];
time_t s_topoffSince[TOPOFF_ALARM_COUNT];
time_t s_thermoSince[THERMO_ALARM_COUNT];
time_t s_doserFailSince[DOSER_CHANNELS];

Model s_model = {};
Model s_next = {};
uint32_t s_lastBuildMs = 0;

void copy(char* dst, size_t n, const char* src) { snprintf(dst, n, "%s", src); }

// Stable sort that moves whole elements with memcpy: padding bytes stay as memset left them, so
// memcmp() of two models only sees real changes (std::sort assigns members, padding undefined).
template <typename T, int N, typename Less>
void sortBytes(T (&a)[N], int n, Less less) {
    T tmp[N];
    int idx[N];
    memcpy(tmp, a, n * sizeof(T));
    for (int i = 0; i < n; i++) idx[i] = i;
    std::stable_sort(idx, idx + n, [&](int x, int y) { return less(tmp[x], tmp[y]); });
    for (int i = 0; i < n; i++) memcpy(&a[i], &tmp[idx[i]], sizeof(T));
}

// Command in flight (lamp_control) + confirmation by heartbeats, then one toast with the result
struct Tracker {
    bool on;
    uint32_t seenFinished;
    uint32_t ackedMs;  // all targets final; 0 = still waiting for ACKs
} s_track = {};

const char* programName(uint64_t id) {
    const lamps::Catalog& c = lamps::catalog();
    for (int i = 0; i < c.count; i++)
        if (c.e[i].id == id && c.e[i].named) return c.e[i].name;
    return "?";
}

const char* modeLabel(uint8_t mode) { return lamps::modeName(mode); }

// Top-off command from the GUI (stage D5): "pending" until the ACK and the next status of the node
// (sent right after a command), at most CONFIRM_MS after the ACK, then one toast with the result.
// Commands sent from the Serial test keys are not tracked here.
struct TopoffTracker {
    bool on;
    TopoffPending kind;
    uint8_t arg8;        // portions
    uint16_t arg16;      // daily limit
    bool autoMode;       // SET_MODE target
    uint32_t seenFinished;
    uint32_t ackedMs;    // command finished (ACK or none); 0 = still waiting
    uint32_t statusCount;  // node().count at ackedMs
} s_topoff = {};

void topoffSend(TopoffPending kind, uint8_t cmd, uint16_t arg) {
    if (!topoff::sendCommand(cmd, arg)) {
        toast(topoff::online() ? "Nie wysłano: poprzednie polecenie dolewki w toku" : "Nie wysłano: dolewka offline",
              Sev::P2);
        return;
    }
    s_topoff.on = true;
    s_topoff.kind = kind;
    s_topoff.seenFinished = topoff::command().finished;
    s_topoff.ackedMs = 0;
    s_lastBuildMs = 0;  // show "pending" at once
}

// Latched alarms still active after a reset, as text for the toast
void topoffResetToast(uint16_t alarms) {
    uint16_t left = alarms & TOPOFF_AL_RESETTABLE;
    if (!left) return toast("Dolewka: alarmy skasowane");
    if (left == TOPOFF_AL_LOW_RESERVOIR) return toast("Skasowano — alarm zbiornika trwa do uzupełnienia", Sev::P3);
    char msg[160] = "Alarm trwa: ";
    for (int i = 0; i < TOPOFF_ALARM_COUNT; i++) {
        if (!(left & TOPOFF_ALARMS[i].bit)) continue;
        size_t n = strlen(msg);
        snprintf(msg + n, sizeof(msg) - n, "%s%s", n > 12 ? "; " : "", TOPOFF_ALARMS[i].text);
    }
    toast(msg, Sev::P3);
}

void topoffResultToast(const topoff::Command& c) {
    if (c.state != topoff::CmdState::Acked) return toast("Dolewka: brak potwierdzenia — sprawdź stan", Sev::P2);
    const topoff::AckBody& a = c.ack;
    char msg[96];
    switch (a.result) {
        case topoff::ACK_OK: break;
        case topoff::ACK_NOT_SERVICE: return toast("Dolewka odrzuciła: porcje tylko w trybie Serwis", Sev::P2);
        case topoff::ACK_CALIBRATION: return toast("Dolewka odrzuciła: trwa kalibracja pompy", Sev::P2);
        case topoff::ACK_PUMP_BUSY: return toast("Dolewka odrzuciła: trwa automatyczna dolewka", Sev::P2);
        case topoff::ACK_QUEUE_FULL:
            snprintf(msg, sizeof(msg), "Dolewka: kolejka pełna — przyjęto %u porcji", a.value);
            return toast(msg, Sev::P2);
        case topoff::ACK_RESET_BLOCKED: return toast("Dolewka: zapis cyklu — skasuj za chwilę", Sev::P2);
        case topoff::ACK_RESERVOIR_EMPTY: return toast("Dolewka odrzuciła: zbiornik RO pusty", Sev::P2);
        case topoff::ACK_STALE_NONCE: return toast("Dolewka odrzuciła: nieaktualne polecenie — spróbuj ponownie", Sev::P2);
        case topoff::ACK_OUT_OF_RANGE:
            snprintf(msg, sizeof(msg), "Dolewka odrzuciła: limit poza zakresem (dopuszczalny %u ml)", a.value);
            return toast(msg, Sev::P2);
        default:
            snprintf(msg, sizeof(msg), "Dolewka odrzuciła polecenie (%s)", topoff::ackName(a.result));
            return toast(msg, Sev::P2);
    }
    switch (c.body.cmd) {
        case topoff::CMD_SET_MODE:
            if (a.value) return toast("Dolewka: tryb Auto");
            snprintf(msg, sizeof(msg), "Dolewka: tryb Serwis (powrót do Auto po %u min)",
                     topoff::node().st.service_left_min);
            return toast(msg);
        case topoff::CMD_PORTIONS: return;  // progress is on the bargraph
        case topoff::CMD_PUMP_STOP: return toast("Dolewka: STOP — bieżąca porcja zostanie dokończona");
        case topoff::CMD_ERROR_RESET: return topoffResetToast(a.alarms);
        case topoff::CMD_SET_DAILY_LIMIT:
            snprintf(msg, sizeof(msg), "Dolewka: limit dobowy %u ml", a.value);
            return toast(msg);
    }
}

void trackTopoff() {
    if (!s_topoff.on) return;
    const topoff::Command& c = topoff::command();
    if (c.state == topoff::CmdState::Waiting || c.finished == s_topoff.seenFinished) return;
    if (!s_topoff.ackedMs) {
        s_topoff.ackedMs = millis() | 1;
        s_topoff.statusCount = topoff::node().count;
    }
    // Keep "pending" until the node's status shows the result (no flash of the old state)
    bool statusAfter = topoff::node().count != s_topoff.statusCount;
    if (c.state == topoff::CmdState::Acked && !statusAfter && millis() - s_topoff.ackedMs < CONFIRM_MS) return;
    s_topoff.on = false;
    s_lastBuildMs = 0;
    topoffResultToast(c);
}

// Thermostat command from the GUI (stage T5): same flow as the top-off node. The node checks every
// rule itself (Service Mode, sensor fault, TEMP_HIGH) — a refusal comes back as a toast.
struct ThermoTracker {
    bool on;
    ThermoPending kind;
    bool autoMode;       // SET_MODE target
    bool heater;         // HEATER target
    uint8_t fan;         // FAN target
    uint32_t seenFinished;
    uint32_t ackedMs;    // command finished (ACK or none); 0 = still waiting
    uint32_t statusCount;  // node().count at ackedMs
} s_thermo = {};

void thermoSend(ThermoPending kind, uint8_t cmd, uint16_t arg) {
    if (!thermo::sendCommand(cmd, arg)) {
        toast(thermo::online() ? "Nie wysłano: poprzednie polecenie termostatu w toku" : "Nie wysłano: termostat offline",
              Sev::P2);
        return;
    }
    s_thermo.on = true;
    s_thermo.kind = kind;
    s_thermo.seenFinished = thermo::command().finished;
    s_thermo.ackedMs = 0;
    s_lastBuildMs = 0;  // show "pending" at once
}

void thermoResultToast(const thermo::Command& c) {
    if (c.state != thermo::CmdState::Acked) return toast("Termostat: brak potwierdzenia — sprawdź stan", Sev::P2);
    const thermo::AckBody& a = c.ack;
    char msg[96];
    switch (a.result) {
        case thermo::ACK_OK: break;
        case thermo::ACK_NOT_SERVICE:
            return toast("Termostat odrzucił: ręczne sterowanie tylko w trybie Serwis", Sev::P2);
        case thermo::ACK_SENSOR_FAULT:
            return toast("Termostat odrzucił: awaria czujnika — grzałka zablokowana", Sev::P2);
        case thermo::ACK_TEMP_HIGH:
            return toast("Termostat odrzucił: temperatura powyżej progu alarmu — grzałka zablokowana", Sev::P2);
        case thermo::ACK_STALE_NONCE:
            return toast("Termostat odrzucił: nieaktualne polecenie — spróbuj ponownie", Sev::P2);
        case thermo::ACK_OUT_OF_RANGE: return toast("Termostat odrzucił: wentylator poza zakresem 0–100 %", Sev::P2);
        default:
            snprintf(msg, sizeof(msg), "Termostat odrzucił polecenie (%s)", thermo::ackName(a.result));
            return toast(msg, Sev::P2);
    }
    switch (c.body.cmd) {
        case thermo::CMD_SET_MODE:
            if (a.value) return toast("Termostat: tryb Auto");
            snprintf(msg, sizeof(msg), "Termostat: tryb Serwis (powrót do Auto po %u min)",
                     (thermo::node().st.service_left_s + 59) / 60);
            return toast(msg);
        case thermo::CMD_ALARM_MUTE:
            if (a.muted) return toast("Termostat: alarm wyciszony — wróci przy kolejnym wystąpieniu");
            return toast("Termostat: brak alarmu do wyciszenia", Sev::P3);
        case thermo::CMD_SENSOR_RESET:
            return toast("Termostat: awaria czujnika skasowana — wróci przy pomiarze, jeśli czujnik dalej nie działa");
        default: return;  // heater / fan: the new state is on the buttons
    }
}

void trackThermo() {
    if (!s_thermo.on) return;
    const thermo::Command& c = thermo::command();
    if (c.state == thermo::CmdState::Waiting || c.finished == s_thermo.seenFinished) return;
    if (!s_thermo.ackedMs) {
        s_thermo.ackedMs = millis() | 1;
        s_thermo.statusCount = thermo::node().count;
    }
    // Keep "pending" until the node's status shows the result (no flash of the old state)
    bool statusAfter = thermo::node().count != s_thermo.statusCount;
    if (c.state == thermo::CmdState::Acked && !statusAfter && millis() - s_thermo.ackedMs < CONFIRM_MS) return;
    s_thermo.on = false;
    s_lastBuildMs = 0;
    thermoResultToast(c);
}

// Doser command from the GUI (stage Z7): same flow as the thermostat; the result waits for the status
// (STOP / RESUME finish in the node's loop) or, for a measurement, for the refreshed tracker catalog.
struct DoserTracker {
    bool on;
    DoserPending kind;
    uint8_t tmpl;
    float value;
    uint32_t seenFinished;
    uint32_t ackedMs;      // command finished (ACK or none); 0 = still waiting
    uint32_t statusCount;  // node().count at ackedMs
} s_doser = {};

void doserSend(DoserPending kind, uint8_t cmd, uint8_t tmpl, float value) {
    if (!doser::sendCommand(cmd, tmpl, value)) {
        toast(doser::online() ? "Nie wysłano: poprzednie polecenie dozownika w toku" : "Nie wysłano: dozownik offline",
              Sev::P2);
        return;
    }
    s_doser.on = true;
    s_doser.kind = kind;
    s_doser.tmpl = tmpl;
    s_doser.value = value;
    s_doser.seenFinished = doser::command().finished;
    s_doser.ackedMs = 0;
    s_lastBuildMs = 0;  // show "pending" at once
}

void doserResultToast(const doser::Command& c) {
    if (c.state != doser::CmdState::Acked) return toast("Dozownik: brak potwierdzenia — sprawdź stan", Sev::P2);
    const doser::AckBody& a = c.ack;
    char msg[96];
    switch (a.result) {
        case doser::ACK_OK: break;
        case doser::ACK_HALTED: return toast("Dozownik odrzucił: błąd krytyczny — kasowanie na dozowniku", Sev::P2);
        case doser::ACK_BAD_SLOT: return toast("Dozownik odrzucił: nie ma takiego parametru", Sev::P2);
        case doser::ACK_BAD_VALUE: return toast("Dozownik odrzucił: niepoprawna wartość", Sev::P2);
        case doser::ACK_FRAM_ERROR: return toast("Dozownik: błąd zapisu FRAM — pomiar nie zapisany", Sev::P1);
        case doser::ACK_BUSY: return toast("Dozownik zajęty — spróbuj ponownie", Sev::P2);
        case doser::ACK_STALE_NONCE: return toast("Dozownik odrzucił: nieaktualne polecenie — spróbuj ponownie", Sev::P2);
        default:
            snprintf(msg, sizeof(msg), "Dozownik odrzucił polecenie (%s)", doser::ackName(a.result));
            return toast(msg, Sev::P2);
    }
    switch (c.body.cmd) {
        case doser::CMD_STOP: return toast("Dozownik: STOP — pompy i przekaźnik główny wyłączone");
        case doser::CMD_RESUME: return toast("Dozownik: dozowanie wznowione");
        case doser::CMD_PARAM_ADD: {
            const doser::ParamEntry& p = doser::catalog().params[c.body.tmpl < doser::PARAM_SLOTS ? c.body.tmpl : 0];
            char v[16];
            snprintf(v, sizeof(v), "%.2f", c.body.value);
            char* dot = strchr(v, '.');
            if (dot) {
                char* e = v + strlen(v) - 1;
                while (e > dot && *e == '0') *e-- = '\0';
                if (e == dot) *e = '\0';
                else *dot = ',';
            }
            snprintf(msg, sizeof(msg), "Dozownik: zapisano %s %s %s", p.name, v, p.unit);
            return toast(msg);
        }
        default: return;
    }
}

void trackDoser() {
    if (!s_doser.on) return;
    const doser::Command& c = doser::command();
    if (c.finished == s_doser.seenFinished) return;
    if (c.state == doser::CmdState::Waiting) {  // replaced by a STOP: that one is tracked now
        s_doser.on = false;
        return;
    }
    if (!s_doser.ackedMs) {
        s_doser.ackedMs = millis() | 1;
        s_doser.statusCount = doser::node().count;
    }
    // Keep "pending" until the node shows the result (no flash of the old state)
    bool shown;
    if (c.body.cmd == doser::CMD_PARAM_ADD)
        shown = doser::paramsCurrent() && doser::node().st.params_rev == c.ack.params_rev;
    else
        shown = doser::node().count != s_doser.statusCount;
    if (c.state == doser::CmdState::Acked && c.ack.result == doser::ACK_OK && !shown &&
        millis() - s_doser.ackedMs < CONFIRM_MS)
        return;
    s_doser.on = false;
    s_lastBuildMs = 0;
    doserResultToast(c);
}

class PanelCommands : public Commands {
public:
    void setMode(uint8_t mode) override {
        if (!lamps::sendMode(mode)) return refused();
        s_track = {true, lamps::command().finished, 0};
        s_lastBuildMs = 0;  // show "pending" at once
    }
    void activateProgram(uint64_t id) override {
        if (!lamps::sendActivate(id)) return refused();
        s_track = {true, lamps::command().finished, 0};
        s_lastBuildMs = 0;
    }
    void refreshPrograms() override {}  // catalog follows catalog_hash by itself
    // Top-off commands (stage D5): the node validates them, the result comes in the ACK and the status
    void topoffSetAuto(bool on) override {
        s_topoff.autoMode = on;
        topoffSend(TopoffPending::Mode, topoff::CMD_SET_MODE, on ? 1 : 0);
    }
    void topoffPortions(uint8_t n) override {
        s_topoff.arg8 = n;
        topoffSend(TopoffPending::Portions, topoff::CMD_PORTIONS, n);
    }
    void topoffStop() override { topoffSend(TopoffPending::Stop, topoff::CMD_PUMP_STOP, 0); }
    void topoffReset() override { topoffSend(TopoffPending::Reset, topoff::CMD_ERROR_RESET, 0); }
    void topoffSetLimit(uint16_t ml) override {
        s_topoff.arg16 = ml;
        topoffSend(TopoffPending::Limit, topoff::CMD_SET_DAILY_LIMIT, ml);
    }

    // Thermostat commands (stage T5): the node validates them, the result comes in the ACK and the status
    void thermoSetAuto(bool on) override {
        s_thermo.autoMode = on;
        thermoSend(ThermoPending::Mode, thermo::CMD_SET_MODE, on ? 1 : 0);
    }
    void thermoMute() override { thermoSend(ThermoPending::Mute, thermo::CMD_ALARM_MUTE, 0); }
    void thermoSensorReset() override { thermoSend(ThermoPending::SensorReset, thermo::CMD_SENSOR_RESET, 0); }
    void thermoHeater(bool on) override {
        s_thermo.heater = on;
        thermoSend(ThermoPending::Heater, thermo::CMD_HEATER, on ? 1 : 0);
    }
    void thermoFan(uint8_t pct) override {
        s_thermo.fan = pct;
        thermoSend(ThermoPending::Fan, thermo::CMD_FAN, pct);
    }
    // Doser: STOP replaces a command still waiting (safety 0), the node checks every rule itself
    void doserStop() override { doserSend(DoserPending::Stop, doser::CMD_STOP, 0, 0); }
    void doserResume() override { doserSend(DoserPending::Resume, doser::CMD_RESUME, 0, 0); }
    void doserParamAdd(uint8_t tmpl, float value) override {
        doserSend(DoserPending::Param, doser::CMD_PARAM_ADD, tmpl, value);
    }

private:
    static void refused() {
        toast(net::connected() ? "Nie wysłano: brak lamp online lub poprzednie polecenie w toku" : "Nie wysłano: brak Wi-Fi",
              Sev::P2);
    }
};
PanelCommands s_commands;

void fillLamps(Model& m) {
    LampGroup& lg = m.lamps;
    for (int i = 0; i < lamps::MAX_LAMPS; i++) {
        const lamps::Lamp* l = lamps::lamp(i);
        if (!l || !l->haveHb) continue;
        LampRow& r = lg.lamps[lg.count++];
        copy(r.name, sizeof(r.name), l->hb.name);
        r.online = l->online;
        r.lastSeen = l->lastHbUtc;
        r.mode = l->hb.mode;
        copy(r.program, sizeof(r.program), l->hb.active_name);
        r.programId = l->hb.active_id;
        r.flags = l->hb.flags & (LAMP_FLAG_ORPHAN | LAMP_FLAG_FRAM | LAMP_FLAG_RTC);
    }

    // Stable order on screen: by name (the listener's slots depend on who was heard first)
    sortBytes(lg.lamps, lg.count, [](const LampRow& a, const LampRow& b) { return strcmp(a.name, b.name) < 0; });

    // Group mode / program: the most common among online lamps (first by name on a tie)
    int best = -1, bestVotes = 0;
    for (int i = 0; i < lg.count; i++) {
        if (!lg.lamps[i].online) continue;
        int votes = 0;
        for (int j = 0; j < lg.count; j++)
            if (lg.lamps[j].online && lg.lamps[j].mode == lg.lamps[i].mode &&
                lg.lamps[j].programId == lg.lamps[i].programId)
                votes++;
        if (votes > bestVotes) {
            best = i;
            bestVotes = votes;
        }
    }
    if (best >= 0) {
        lg.mode = lg.lamps[best].mode;
        lg.programId = lg.lamps[best].programId;
        copy(lg.program, sizeof(lg.program), lg.lamps[best].program);
        for (int i = 0; i < lg.count; i++) {
            const LampRow& r = lg.lamps[i];
            if (r.online && (r.mode != lg.mode || r.programId != lg.programId)) lg.mismatch = true;
        }
    }
    lg.pending = Pending::None;
    if (s_track.on) {
        const lamps::Command& c = lamps::command();
        lg.pending = c.kind == lamps::CmdKind::Mode ? Pending::Mode : Pending::Program;
        lg.pendingMode = c.mode;
        lg.pendingProgram = c.programId;
    }
}

void fillPrograms(Model& m) {
    const lamps::Catalog& c = lamps::catalog();
    for (int i = 0; i < c.count && m.programCount < MAX_PROGRAMS; i++) {
        if (!c.e[i].named) continue;
        Program& p = m.programs[m.programCount++];
        p.id = c.e[i].id;
        copy(p.name, sizeof(p.name), c.e[i].name);
    }
    // Alphabetical, like the lamps' GUI
    sortBytes(m.programs, m.programCount, [](const Program& a, const Program& b) { return strcmp(a.name, b.name) < 0; });
    m.programsLoading = m.programCount == 0 && (c.busy || !c.valid);
}

void fillTopoff(Model& m) {
    const topoff::Node& n = topoff::node();
    TopoffView& t = m.topoff;
    if (!n.have) return;
    const topoff::StatusBody& s = n.st;
    t.present = true;
    t.online = topoff::online();
    t.controls = topoff::stats().enabled;  // key derived (stage D5)
    t.lastSeen = n.lastUtc;
    copy(t.name, sizeof(t.name), s.name);
    t.status = s.node_status;
    t.autoMode = s.auto_mode != 0;
    t.serviceLeftMin = s.service_left_min;
    t.state = s.algo_state;
    t.phaseRemainingS = s.phase_remaining_s;
    t.pumpOn = s.flags & topoff::SF_PUMP_ON;
    t.sumpLow = s.flags & topoff::SF_SUMP_LOW;
    t.manualSession = s.flags & topoff::SF_MANUAL_SESSION;
    t.manualLeft = s.manual_left;
    t.manualDone = s.manual_done;
    t.volume24h = s.volume_24h_ml;
    t.dailyLimit = s.daily_limit_ml;
    t.dose = s.dose_ml;
    t.resZone = s.res_zone <= TZ_UNKNOWN ? s.res_zone : (uint8_t)TZ_UNKNOWN;
    t.resPct = s.res_pct;
    t.resReservePct = s.res_reserve_pct;
    t.resAlarmPct = s.res_alarm_pct;
    t.resPortions = s.res_portions;
    t.resHoursX10 = s.res_hours_x10;
    t.resEstimated = s.flags & topoff::SF_RES_ESTIMATED;
    t.alarms = s.alarms;
    t.pending = s_topoff.on ? s_topoff.kind : TopoffPending::None;
    t.pendingAuto = s_topoff.autoMode;
    t.pendingPortions = s_topoff.arg8;
    t.pendingLimit = s_topoff.arg16;
}

// Same texts as the simulator: reservoir on line 1, session / Service / 24 h on line 2
void fillTopoffTile(Model& m) {
    const TopoffView& tv = m.topoff;
    NodeTile& t = m.tiles[m.tileCount++];
    copy(t.title, sizeof(t.title), "Dolewka");
    t.hasScreen = true;
    t.target = Screen::Topoff;
    if (!tv.present || !tv.online) {
        t.status = Sev::Offline;
        copy(t.line1, sizeof(t.line1), tv.present ? "Brak łączności" : "Brak danych");
        return;
    }
    Sev worst = Sev::Ok;
    for (int i = 0; i < TOPOFF_ALARM_COUNT; i++)
        if ((tv.alarms & TOPOFF_ALARMS[i].bit) && (uint8_t)TOPOFF_ALARMS[i].prio > (uint8_t)worst)
            worst = TOPOFF_ALARMS[i].prio;
    t.status = worst;
    if (tv.resZone == TZ_UNKNOWN) copy(t.line1, sizeof(t.line1), "RO: poziom nieznany");
    else if (tv.resHoursX10 >= 0)
        snprintf(t.line1, sizeof(t.line1), "RO %u %% · ~%d h", tv.resPct, (tv.resHoursX10 + 5) / 10);
    else snprintf(t.line1, sizeof(t.line1), "RO %u %%", tv.resPct);
    if (tv.manualSession)
        snprintf(t.line2, sizeof(t.line2), "Porcje: %u z %u", tv.manualDone + 1, tv.manualDone + tv.manualLeft);
    else if (!tv.autoMode)
        snprintf(t.line2, sizeof(t.line2), "Serwis · Auto za %u min", tv.serviceLeftMin);
    else snprintf(t.line2, sizeof(t.line2), "24 h: %u / %u ml", tv.volume24h, tv.dailyLimit);
}

void fillThermo(Model& m) {
    const thermo::Node& n = thermo::node();
    ThermoView& t = m.thermo;
    if (!n.have) return;
    const thermo::StatusBody& s = n.st;
    t.present = true;
    t.online = thermo::online();
    t.controls = thermo::stats().enabled;  // key derived (stage T5)
    t.lastSeen = n.lastUtc;
    copy(t.name, sizeof(t.name), s.name);
    t.status = s.node_status;
    t.autoMode = s.auto_mode != 0;
    t.serviceLeftS = s.service_left_s;
    t.state = s.algo_state <= TH_TREND ? s.algo_state : (uint8_t)TH_IDLE;
    t.tempValid = s.flags & thermo::SF_TEMP_VALID;
    t.tempX100 = s.temp_x100;
    t.heaterOn = s.flags & thermo::SF_HEATER_ON;
    t.fanPct = s.fan_pct <= 100 ? s.fan_pct : 100;
    t.inBuffer = s.flags & thermo::SF_IN_BUFFER;
    t.alarms = s.alarms;
    t.muted = s.muted & s.alarms;
    t.pending = s_thermo.on ? s_thermo.kind : ThermoPending::None;
    t.pendingAuto = s_thermo.autoMode;
    t.pendingHeater = s_thermo.heater;
    t.pendingFan = s_thermo.fan;
}

// Temperature on line 1, state / Service countdown on line 2 (texts shared with the simulator)
void fillThermoTile(Model& m) {
    const ThermoView& tv = m.thermo;
    NodeTile& t = m.tiles[m.tileCount++];
    copy(t.title, sizeof(t.title), "Termostat");
    t.hasScreen = true;
    t.target = Screen::Thermo;
    if (!tv.present || !tv.online) {
        t.status = Sev::Offline;
        copy(t.line1, sizeof(t.line1), tv.present ? "Brak łączności" : "Brak danych");
        return;
    }
    Sev worst = Sev::Ok;
    for (int i = 0; i < THERMO_ALARM_COUNT; i++)
        if ((tv.alarms & THERMO_ALARMS[i].bit) && (uint8_t)THERMO_ALARMS[i].prio > (uint8_t)worst)
            worst = THERMO_ALARMS[i].prio;
    t.status = worst;
    thermoTileLines(tv, t.line1, sizeof(t.line1), t.line2, sizeof(t.line2));
}

void fillDoser(Model& m) {
    const doser::Node& n = doser::node();
    DoserView& d = m.doser;
    if (!n.have) return;
    const doser::StatusBody& s = n.st;
    const doser::Catalog& cat = doser::catalog();
    d.present = true;
    d.online = doser::online();
    d.controls = doser::stats().enabled;  // key derived (stage Z7)
    d.lastSeen = n.lastUtc;
    copy(d.name, sizeof(d.name), s.name);
    d.state = s.state <= DZ_HALTED ? s.state : (uint8_t)DZ_HALTED;
    d.stopped = s.flags & doser::SF_STOPPED;
    d.critError = d.state == DZ_HALTED ? s.crit_error : (uint8_t)DZ_CRIT_NONE;
    d.critChannel = s.crit_channel;
    d.activeChannel = s.active_channel < DOSER_CHANNELS ? (int8_t)s.active_channel : (int8_t)-1;
    d.activeLeftS = s.active_left_s;
    d.namesLoaded = cat.notePagesHave == (1u << doser::NOTE_PAGES) - 1;
    d.paramsLoaded = cat.paramPagesHave == (1u << doser::PARAM_PAGES) - 1;
    for (int i = 0; i < DOSER_CHANNELS; i++) {
        const doser::ChStatus& c = s.ch[i];
        DoserChannel& v = d.ch[i];
        const char* name = doser::channelName(i);
        copy(v.name, sizeof(v.name), name ? name : "");
        v.enabled = c.flags & doser::CF_ENABLED;
        v.valid = c.flags & doser::CF_VALID;
        v.dosingDay = c.flags & doser::CF_DOSING_DAY;
        v.duration = c.flags & doser::CF_DURATION;
        v.todayX10 = c.today_x10;
        v.dailyX10 = c.daily_x10;
        v.done = c.done;
        v.planned = c.planned;
        v.failed = c.failed;
        v.next = c.next_utc;
    }
    for (int i = 0; i < DOSER_PARAMS; i++) {
        if (!(cat.paramPagesHave & (1u << (i / doser::PARAMS_PER_PAGE)))) continue;
        const doser::ParamEntry& e = cat.params[i];
        DoserParam& p = d.params[i];
        p.used = e.flags & doser::PF_USED;
        if (!p.used) continue;
        copy(p.name, sizeof(p.name), e.name);
        copy(p.unit, sizeof(p.unit), e.unit);
        p.hasLast = e.flags & doser::PF_HAS_LAST;
        if (p.hasLast) {
            p.last = e.last;
            p.lastTime = e.last_utc;
        }
        p.hasPrev = e.flags & doser::PF_HAS_PREV;
        if (p.hasPrev) p.prev = e.prev;
    }
    d.pending = s_doser.on ? s_doser.kind : DoserPending::None;
    d.pendingParam = s_doser.tmpl;
}

// Nearest dose on line 1, doses of the day / Stopped / Halted on line 2 (texts shared with the simulator)
void fillDoserTile(Model& m) {
    const DoserView& dv = m.doser;
    NodeTile& t = m.tiles[m.tileCount++];
    copy(t.title, sizeof(t.title), "Dozownik");
    t.hasScreen = true;
    t.target = Screen::Doser;
    if (!dv.present || !dv.online) {
        t.status = Sev::Offline;
        copy(t.line1, sizeof(t.line1), dv.present ? "Brak łączności" : "Brak danych");
        return;
    }
    Sev worst = Sev::Ok;
    if (dv.critError != DZ_CRIT_NONE || dv.state == DZ_HALTED) worst = Sev::P1;
    else
        for (int i = 0; i < DOSER_CHANNELS; i++)
            if (dv.ch[i].failed) worst = Sev::P2;
    t.status = worst;
    doserTileLines(dv, t.line1, sizeof(t.line1), t.line2, sizeof(t.line2));
}

void fillTiles(Model& m) {
    fillTopoffTile(m);
    fillDoserTile(m);
    fillThermoTile(m);
    NodeTile& t = m.tiles[m.tileCount++];
    copy(t.title, sizeof(t.title), "Panel");
    t.status = m.wifi ? Sev::Ok : Sev::P2;
    if (m.wifi) snprintf(t.line1, sizeof(t.line1), "Wi-Fi %d dBm", m.rssi);
    else copy(t.line1, sizeof(t.line1), "brak Wi-Fi");
    snprintf(t.line2, sizeof(t.line2), "FW %s%s", PANEL_FW_VERSION, m.timeValid ? "" : " · brak czasu");
    t.hasScreen = false;
}

void fillAlarms(Model& m) {
    time_t now = time(nullptr);
    uint32_t up = millis();
    auto add = [&](bool on, time_t& since, Sev prio, const char* node, const char* text, Screen target) {
        if (!on) {
            since = 0;
            return;
        }
        if (!since) since = now;
        if (m.alarmCount >= MAX_ALARMS) return;
        Alarm& a = m.alarms[m.alarmCount++];
        a.prio = prio;
        copy(a.node, sizeof(a.node), node);
        copy(a.text, sizeof(a.text), text);
        a.since = since;
        a.target = target;
    };

    int lampsSeen = 0;
    for (int i = 0; i < lamps::MAX_LAMPS; i++) {
        const lamps::Lamp* l = lamps::lamp(i);
        bool have = l && l->haveHb;
        if (have) lampsSeen++;
        const char* name = have ? l->hb.name : "";
        uint8_t f = have ? l->hb.flags : 0;
        add(have && !l->online, s_lampSince[i][LA_OFFLINE], Sev::P2, name, "brak łączności", Screen::Lamps);
        add(have && (f & lamps::HB_FLAG_FRAM_FAIL), s_lampSince[i][LA_FRAM], Sev::P2, name,
            "awaria FRAM — praca z RAM", Screen::Lamps);
        add(have && (f & lamps::HB_FLAG_RTC_FAIL), s_lampSince[i][LA_RTC], Sev::P3, name, "awaria zegara RTC",
            Screen::Lamps);
        add(have && (f & lamps::HB_FLAG_ORPHAN), s_lampSince[i][LA_ORPHAN], Sev::P3, name,
            "aktywny program usunięty w innej lampie", Screen::Lamps);
    }
    add(m.lamps.mismatch && m.lamps.pending == Pending::None, s_panelSince[PA_MISMATCH], Sev::P3, "Lampy", "rozjazd trybu lub programu", Screen::Lamps);
    add(lampsSeen == 0 && up > LAMPS_GRACE_MS && lamps::stats().enabled, s_panelSince[PA_NO_LAMPS], Sev::P2, "Lampy",
        "brak heartbeatów lamp", Screen::Lamps);
    // Top-off: offline = P2 (TOPOFF_OFFLINE), otherwise one alarm per bit of the last status
    const TopoffView& tv = m.topoff;
    add(tv.present && !tv.online, s_panelSince[PA_TOPOFF_OFFLINE], Sev::P2, "Dolewka", "brak łączności",
        Screen::Topoff);
    add(!tv.present && up > TOPOFF_GRACE_MS && topoff::stats().enabled, s_panelSince[PA_TOPOFF_NONE], Sev::P2,
        "Dolewka", "brak statusu dolewki", Screen::Topoff);
    for (int i = 0; i < TOPOFF_ALARM_COUNT; i++)
        add(tv.online && (tv.alarms & TOPOFF_ALARMS[i].bit), s_topoffSince[i], TOPOFF_ALARMS[i].prio, "Dolewka",
            TOPOFF_ALARMS[i].text, Screen::Topoff);
    // Thermostat: offline = P2 (THERMO_OFFLINE), otherwise one alarm per bit (muted ones say so)
    const ThermoView& th = m.thermo;
    add(th.present && !th.online, s_panelSince[PA_THERMO_OFFLINE], Sev::P2, "Termostat", "brak łączności",
        Screen::Thermo);
    add(!th.present && up > THERMO_GRACE_MS && thermo::stats().enabled, s_panelSince[PA_THERMO_NONE], Sev::P2,
        "Termostat", "brak statusu termostatu", Screen::Thermo);
    for (int i = 0; i < THERMO_ALARM_COUNT; i++) {
        char text[64];
        snprintf(text, sizeof(text), "%s%s", THERMO_ALARMS[i].text,
                 (th.muted & THERMO_ALARMS[i].bit) ? " (wyciszony)" : "");
        add(th.online && (th.alarms & THERMO_ALARMS[i].bit), s_thermoSince[i], THERMO_ALARMS[i].prio, "Termostat",
            text, Screen::Thermo);
    }
    // Doser: offline = P2 (DOSER_OFFLINE), critical error P1 (cleared only on the node), failed doses P2
    const DoserView& dz = m.doser;
    add(dz.present && !dz.online, s_panelSince[PA_DOSER_OFFLINE], Sev::P2, "Dozownik", "brak łączności",
        Screen::Doser);
    add(!dz.present && up > DOSER_GRACE_MS && doser::stats().enabled, s_panelSince[PA_DOSER_NONE], Sev::P2,
        "Dozownik", "brak statusu dozownika", Screen::Doser);
    {
        char text[64];
        switch (dz.critError) {
            case DZ_CRIT_PUMP_TIMEOUT:
                snprintf(text, sizeof(text), "pompa CH%u pracowała za długo — kasowanie na dozowniku",
                         dz.critChannel + 1);
                break;
            case DZ_CRIT_FRAM: copy(text, sizeof(text), "awaria FRAM — kasowanie na dozowniku"); break;
            case DZ_CRIT_RTC: copy(text, sizeof(text), "awaria RTC — kasowanie na dozowniku"); break;
            default: copy(text, sizeof(text), "błąd krytyczny — kasowanie na dozowniku"); break;
        }
        add(dz.online && dz.state == DZ_HALTED, s_panelSince[PA_DOSER_CRIT], Sev::P1, "Dozownik", text, Screen::Doser);
    }
    for (int i = 0; i < DOSER_CHANNELS; i++) {
        char text[64];
        const DoserChannel& c = dz.ch[i];
        if (c.name[0]) snprintf(text, sizeof(text), "%s: nieudana dawka (%u)", c.name, c.failed);
        else snprintf(text, sizeof(text), "CH%d: nieudana dawka (%u)", i + 1, c.failed);
        add(dz.online && c.failed, s_doserFailSince[i], Sev::P2, "Dozownik", text, Screen::Doser);
    }
    add(!m.wifi && up > WIFI_GRACE_MS, s_panelSince[PA_WIFI], Sev::P2, "Panel", "brak Wi-Fi", Screen::Overview);
    add(!m.timeValid && up > TIME_GRACE_MS, s_panelSince[PA_TIME], Sev::P3, "Panel", "brak czasu (NTP)",
        Screen::Overview);

    sortBytes(m.alarms, m.alarmCount, [](const Alarm& a, const Alarm& b) {
        if (a.prio != b.prio) return (uint8_t)a.prio > (uint8_t)b.prio;
        return a.since < b.since;
    });
}

// Heartbeats of the lamps that acknowledged show the commanded state
bool confirmedByHeartbeats(const lamps::Command& c) {
    for (int i = 0; i < c.count; i++) {
        if (c.t[i].state != lamps::TargetState::Done) continue;
        const lamps::Lamp* l = lamps::lamp(c.t[i].slot);
        if (!l || !l->haveHb) continue;
        if (c.kind == lamps::CmdKind::Mode ? l->hb.mode != c.mode : l->hb.active_id != c.programId) return false;
    }
    return true;
}

void resultToast(const lamps::Command& c) {
    char names[96] = "";
    int done = 0, rejected = 0, noAck = 0;
    for (int i = 0; i < c.count; i++) {
        const lamps::CmdTarget& t = c.t[i];
        if (t.state == lamps::TargetState::Done) {
            done++;
            continue;
        }
        if (t.state == lamps::TargetState::Rejected) rejected++;
        else noAck++;
        size_t n = strlen(names);
        snprintf(names + n, sizeof(names) - n, "%s%s", n ? ", " : "", t.name);
    }
    char msg[160];
    if (rejected) {
        snprintf(msg, sizeof(msg), "Program odrzucony (usunięty w GUI lampy): %s", names);
        toast(msg, Sev::P2);
    } else if (noAck) {
        snprintf(msg, sizeof(msg), "Brak potwierdzenia od: %s", names);
        toast(msg, Sev::P2);
    } else if (c.kind == lamps::CmdKind::Mode) {
        snprintf(msg, sizeof(msg), "Tryb %s ustawiony (lampy: %d)", modeLabel(c.mode), done);
        toast(msg);
    } else {
        snprintf(msg, sizeof(msg), "Program „%s” ustawiony (lampy: %d)", programName(c.programId), done);
        toast(msg);
    }
}

void trackCommand() {
    if (!s_track.on) return;
    const lamps::Command& c = lamps::command();
    if (c.active || c.finished == s_track.seenFinished) return;
    if (!s_track.ackedMs) s_track.ackedMs = millis() | 1;
    if (!confirmedByHeartbeats(c) && millis() - s_track.ackedMs < CONFIRM_MS) return;
    s_track.on = false;
    s_lastBuildMs = 0;
    resultToast(c);
}

void build(Model& m) {
    memset(&m, 0, sizeof(m));
    m.wifi = net::connected();
    m.rssi = m.wifi ? net::rssi() : 0;
    m.timeValid = net::timeValid();
    fillLamps(m);
    fillPrograms(m);
    fillTopoff(m);
    fillThermo(m);
    fillDoser(m);
    fillTiles(m);
    fillAlarms(m);
}

}  // namespace

void update() {
    trackCommand();
    trackTopoff();
    trackThermo();
    trackDoser();
    if (s_lastBuildMs && millis() - s_lastBuildMs < REBUILD_MS) return;
    s_lastBuildMs = millis();
    build(s_next);
    s_next.version = s_model.version;
    // Version changes only when something visible changed (both copies are memset first: padding equal)
    if (memcmp(&s_next, &s_model, sizeof(Model)) != 0) {
        uint32_t v = s_model.version + 1;
        memcpy(&s_model, &s_next, sizeof(Model));
        s_model.version = v;
    }
}

Model& model() { return s_model; }

Commands& commands() { return s_commands; }

}  // namespace app

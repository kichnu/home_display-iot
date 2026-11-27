// L2 doser node (docs/PLAN_DOZOWNIK.md): summary (state, first alarm, nearest dose), the day plan of every
// enabled channel (name = selected note, dosed today / daily dose, events done / planned, failed, next dose),
// emergency STOP (no confirmation, safety 0) / Resume (dialog, refused by the node with a critical error) and
// the way to the parameter tracker. Channel names and notes are read only (edited in the node's web GUI).
// Tracker screen: templates with the last value, a new measurement from a numeric keypad.
// A tapped control shows "sent" (accent outline) until the node's ACK and next status (DoserView::pending);
// without DoserView::controls both screens are read only.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gui_internal.h"

namespace gui {

namespace {

const DoserView& dv() { return g.m->doser; }
bool dOnline() { return dv().present && dv().online; }
bool dBusy() { return dv().pending != DoserPending::None; }
bool dCtl() { return dOnline() && dv().controls; }

const char* stateName(uint8_t s) {
    switch (s) {
        case DZ_RUNNING: return "Pracuje";
        case DZ_STOPPED: return "Wstrzymany";
        case DZ_HALTED: return "Zatrzymany";
    }
    return "?";
}

// "12,5" from a value ×10 (Polish decimal comma)
void fmtX10(uint16_t v, char* buf, size_t n) { snprintf(buf, n, "%u,%u", v / 10, v % 10); }

// Value of a measurement: up to 2 decimals, trailing zeros dropped, decimal comma
void fmtValue(float v, char* buf, size_t n) {
    snprintf(buf, n, "%.2f", v);
    char* dot = strchr(buf, '.');
    if (dot) {
        char* e = buf + strlen(buf) - 1;
        while (e > dot && *e == '0') *e-- = '\0';
        if (e == dot) *e = '\0';
        else *dot = ',';
    }
}

// Age of a measurement: "15 min", "5 h", "3 dni"
void fmtAge(time_t t, char* buf, size_t n) {
    long s = t ? (long)(time(nullptr) - t) : -1;
    if (s < 0) snprintf(buf, n, "-");
    else if (s < 3600) snprintf(buf, n, "%ld min", s / 60);
    else if (s < 48 * 3600) snprintf(buf, n, "%ld h", s / 3600);
    else snprintf(buf, n, "%ld dni", s / 86400);
}

const char* const WEEKDAYS[] = {"nd", "pn", "wt", "śr", "cz", "pt", "sb"};

// "14:15", "jutro 02:15", "pt 14:15" (local time)
void fmtNext(time_t t, char* buf, size_t n) {
    if (!t) {
        snprintf(buf, n, "—");
        return;
    }
    struct tm lt, ln;
    localtime_r(&t, &lt);
    time_t now = time(nullptr);
    int days = -1;
    for (int d = 0; d <= 7; d++) {
        time_t probe = now + (time_t)d * 86400;
        localtime_r(&probe, &ln);
        if (ln.tm_year == lt.tm_year && ln.tm_yday == lt.tm_yday) {
            days = d;
            break;
        }
    }
    if (days == 0) snprintf(buf, n, "%02d:%02d", lt.tm_hour, lt.tm_min);
    else if (days == 1) snprintf(buf, n, "jutro %02d:%02d", lt.tm_hour, lt.tm_min);
    else snprintf(buf, n, "%s %02d:%02d", WEEKDAYS[lt.tm_wday], lt.tm_hour, lt.tm_min);
}

// Channel with the nearest dose (−1 = none)
int nearestChannel(const DoserView& d) {
    int best = -1;
    for (int i = 0; i < DOSER_CHANNELS; i++) {
        const DoserChannel& c = d.ch[i];
        if (!c.enabled || !c.next) continue;
        if (best < 0 || c.next < d.ch[best].next) best = i;
    }
    return best;
}

// "Calcium" or "CH3" for a channel without a name
void chName(const DoserView& d, int i, char* buf, size_t n) {
    if (d.ch[i].name[0]) snprintf(buf, n, "%s", d.ch[i].name);
    else snprintf(buf, n, "CH%d", i + 1);
}

lv_obj_t* card(lv_obj_t* parent) {
    lv_obj_t* c = lv_obj_create(parent);
    lv_obj_set_style_bg_color(c, color(C_SURFACE), 0);
    lv_obj_set_style_border_width(c, 0, 0);
    lv_obj_set_style_pad_hor(c, 12, 0);
    lv_obj_set_style_pad_ver(c, 8, 0);
    lv_obj_set_style_pad_row(c, 4, 0);
    lv_obj_set_flex_flow(c, LV_FLEX_FLOW_COLUMN);
    lv_obj_remove_flag(c, LV_OBJ_FLAG_SCROLLABLE);
    return c;
}

lv_obj_t* button(lv_obj_t* parent, const char* text, lv_obj_t** labelOut = nullptr) {
    lv_obj_t* b = lv_button_create(parent);
    lv_obj_set_style_bg_color(b, color(C_SURFACE2), 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_set_style_border_color(b, color(C_ACCENT), 0);
    lv_obj_t* l = label(b, fonts().title, C_TEXT, text);
    lv_obj_center(l);
    if (labelOut) *labelOut = l;
    return b;
}

void setEnabled(lv_obj_t* o, bool on) {
    if (on) lv_obj_remove_state(o, LV_STATE_DISABLED);
    else lv_obj_add_state(o, LV_STATE_DISABLED);
}

void setSent(lv_obj_t* o, bool on) { lv_obj_set_style_border_width(o, on ? 4 : 0, 0); }

void setShown(lv_obj_t* o, bool on) {
    if (on) lv_obj_remove_flag(o, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
}

// Summary card shared by both screens: state · first alarm · right-hand text
struct Summary {
    lv_obj_t* state;
    lv_obj_t* alarm;
    lv_obj_t* right;
};

Summary summary(lv_obj_t* parent) {
    Summary s;
    lv_obj_t* sum = card(parent);
    lv_obj_set_size(sum, lv_pct(100), 48);
    lv_obj_set_flex_flow(sum, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(sum, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_ver(sum, 0, 0);
    lv_obj_set_style_pad_column(sum, 16, 0);
    s.state = label(sum, fonts().title, C_OK, "");
    s.alarm = label(sum, fonts().body, C_MUTED, "");
    lv_obj_set_flex_grow(s.alarm, 1);
    lv_label_set_long_mode(s.alarm, LV_LABEL_LONG_DOT);
    s.right = label(sum, fonts().body, C_TEXT, "");
    return s;
}

// false: no status / offline (texts already set)
bool refreshSummary(const Summary& s) {
    const DoserView& d = dv();
    char buf[96];
    lv_label_set_text(s.right, "");
    if (!d.present) {
        lv_label_set_text(s.state, "Brak danych");
        lv_obj_set_style_text_color(s.state, color(C_OFFLINE), 0);
        lv_label_set_text(s.alarm, "czekam na status dozownika");
        lv_obj_set_style_text_color(s.alarm, color(C_MUTED), 0);
        return false;
    }
    if (!d.online) {
        char ago[24];
        formatAgo(d.lastSeen, ago, sizeof(ago));
        lv_label_set_text(s.state, "Brak łączności");
        lv_obj_set_style_text_color(s.state, color(C_OFFLINE), 0);
        snprintf(buf, sizeof(buf), "ostatni status %s temu", ago);
        lv_label_set_text(s.alarm, buf);
        lv_obj_set_style_text_color(s.alarm, color(C_MUTED), 0);
        return false;
    }
    Sev sev = doserSev();
    lv_label_set_text(s.state, stateName(d.state));
    uint32_t col = sevColor(sev);
    if (d.state == DZ_HALTED) col = C_P1;
    else if (d.state == DZ_STOPPED && sev == Sev::Ok) col = C_ACCENT;  // a status, not an alarm
    lv_obj_set_style_text_color(s.state, color(col), 0);

    const Alarm* first = nullptr;
    for (int i = 0; i < g.m->alarmCount && !first; i++)
        if (g.m->alarms[i].target == Screen::Doser) first = &g.m->alarms[i];
    lv_label_set_text(s.alarm, first ? first->text : "");
    lv_obj_set_style_text_color(s.alarm, color(first ? sevColor(first->prio) : C_MUTED), 0);
    return true;
}

}  // namespace

// ============================================================================
// L2: day plan, STOP / Resume
// ============================================================================

namespace doser {

namespace {
constexpr int32_t SIDE_W = 170;
constexpr int32_t ROW_H_TABLE = 36;
constexpr int32_t COL_NAME = 190;
constexpr int32_t COL_TODAY = 135;
constexpr int32_t COL_DOSES = 50;
constexpr int32_t COL_FAILED = 34;

struct Row {
    lv_obj_t* obj;
    lv_obj_t* name;
    lv_obj_t* today;
    lv_obj_t* bar;
    lv_obj_t* doses;
    lv_obj_t* failed;
    lv_obj_t* next;
};
Row s_rows[DOSER_CHANNELS];
Summary s_sum;
lv_obj_t* s_table = nullptr;
lv_obj_t* s_disabled = nullptr;
lv_obj_t* s_empty = nullptr;
lv_obj_t* s_btnStop = nullptr;
lv_obj_t* s_btnStopLabel = nullptr;
lv_obj_t* s_btnTracker = nullptr;
lv_obj_t* s_btnTrackerLabel = nullptr;
lv_obj_t* s_hint = nullptr;

lv_obj_t* cell(lv_obj_t* row, int32_t w, const lv_font_t* f, uint32_t col) {
    lv_obj_t* l = label(row, f, col, "");
    if (w > 0) lv_obj_set_width(l, w);
    else lv_obj_set_flex_grow(l, 1);
    lv_obj_set_height(l, lv_font_get_line_height(f));  // one line, cut with "…"
    lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
    return l;
}

lv_obj_t* tableRow(lv_obj_t* parent) {
    lv_obj_t* r = box(parent);
    lv_obj_set_size(r, lv_pct(100), ROW_H_TABLE);
    lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(r, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(r, 8, 0);
    lv_obj_set_style_pad_hor(r, 4, 0);
    lv_obj_set_style_radius(r, 4, 0);
    return r;
}

void resumeOk() {
    if (dCtl() && !dBusy() && dv().stopped) g.cmd->doserResume();
}

void onStop(lv_event_t*) {
    const DoserView& d = dv();
    if (!dCtl()) return;
    if (d.stopped) {
        if (dBusy()) return;
        confirm("Wznowić dozowanie?",
                "Przekaźnik główny i harmonogram włączą się ponownie. Dawki z czasu wstrzymania — tak jak po "
                "ponownym włączeniu harmonogramu w web GUI.",
                "Wznów", resumeOk);
        return;
    }
    if (d.pending == DoserPending::Stop) return;
    g.cmd->doserStop();  // safety 0: no confirmation, also replaces a command still waiting
}

void onTracker(lv_event_t*) { navigate(Screen::DoserTracker); }

void refreshTable() {
    const DoserView& d = dv();
    bool on = dOnline();
    int nearest = on && d.state == DZ_RUNNING ? nearestChannel(d) : -1;
    char buf[48], a[12], b[12];
    char off[64] = "";
    int shown = 0;
    for (int i = 0; i < DOSER_CHANNELS; i++) {
        const DoserChannel& c = d.ch[i];
        Row& r = s_rows[i];
        if (!d.present || !c.enabled) {
            setShown(r.obj, false);
            if (d.present) {
                size_t n = strlen(off);
                snprintf(off + n, sizeof(off) - n, "%sCH%d", n ? ", " : "", i + 1);
            }
            continue;
        }
        setShown(r.obj, true);
        shown++;
        bool active = on && d.activeChannel == i;
        lv_obj_set_style_bg_opa(r.obj, active ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
        lv_obj_set_style_bg_color(r.obj, color(C_SURFACE2), 0);

        char name[32];
        chName(d, i, name, sizeof(name));
        snprintf(buf, sizeof(buf), "%s%d  %s", active ? LV_SYMBOL_PLAY " " : "", i + 1, name);
        lv_label_set_text(r.name, buf);
        lv_obj_set_style_text_color(r.name, color(on ? (c.name[0] ? C_TEXT : C_MUTED) : C_OFFLINE), 0);

        const char* unit = c.duration ? "s" : "ml";
        if (active) {
            snprintf(buf, sizeof(buf), "dozuje… %u s", d.activeLeftS);
            lv_label_set_text(r.today, buf);
            lv_obj_set_style_text_color(r.today, color(C_ACCENT), 0);
        } else if (!c.valid) {
            lv_label_set_text(r.today, "konfiguracja!");
            lv_obj_set_style_text_color(r.today, color(C_P3), 0);
        } else {
            fmtX10(c.todayX10, a, sizeof(a));
            fmtX10(c.dailyX10, b, sizeof(b));
            snprintf(buf, sizeof(buf), "%s / %s %s", a, b, unit);
            lv_label_set_text(r.today, buf);
            lv_obj_set_style_text_color(r.today, color(on ? C_TEXT : C_OFFLINE), 0);
        }
        int pct = c.dailyX10 ? (int)((uint32_t)c.todayX10 * 100 / c.dailyX10) : 0;
        lv_bar_set_value(r.bar, pct > 100 ? 100 : pct, LV_ANIM_OFF);
        setShown(r.bar, c.valid && !active);

        if (!c.valid || !c.dosingDay) snprintf(buf, sizeof(buf), "—");
        else snprintf(buf, sizeof(buf), "%u/%u", c.done, c.planned);
        lv_label_set_text(r.doses, buf);
        lv_obj_set_style_text_color(r.doses, color(on ? C_TEXT : C_OFFLINE), 0);
        if (c.failed) {
            snprintf(buf, sizeof(buf), "×%u", c.failed);
            lv_label_set_text(r.failed, buf);
        } else {
            lv_label_set_text(r.failed, "");
        }

        if (active) snprintf(buf, sizeof(buf), "teraz");
        else fmtNext(c.next, buf, sizeof(buf));
        lv_label_set_text(r.next, buf);
        uint32_t nc = C_TEXT;
        if (!on || d.state != DZ_RUNNING) nc = C_OFFLINE;  // stopped / halted: nothing runs
        else if (active || i == nearest) nc = C_ACCENT;
        lv_obj_set_style_text_color(r.next, color(nc), 0);
    }
    if (off[0]) {
        size_t n = strlen(off);
        snprintf(off + n, sizeof(off) - n, " wyłączone");
    }
    lv_label_set_text(s_disabled, off);
    setShown(s_disabled, off[0] != '\0');
    setShown(s_empty, !d.present || shown == 0);
    lv_label_set_text(s_empty, d.present ? "Brak włączonych kanałów" : "Czekam na status dozownika");
}

void refreshControls() {
    const DoserView& d = dv();
    bool on = dOnline();
    bool c = dCtl();
    bool stopped = on && d.stopped;
    bool pendingStop = d.pending == DoserPending::Stop;
    bool pendingResume = d.pending == DoserPending::Resume;
    lv_label_set_text(s_btnStopLabel, stopped ? LV_SYMBOL_PLAY "  Wznów" : LV_SYMBOL_STOP "  STOP");
    lv_obj_set_style_bg_color(s_btnStop, color(stopped ? C_ACCENT : on ? C_P1 : C_SURFACE2), 0);
    setSent(s_btnStop, pendingStop || pendingResume);
    // STOP in every state (also with a critical error); Resume refused by the node while halted
    bool halted = d.critError != DZ_CRIT_NONE;
    // STOP always (also over a waiting command); Resume only without another command in flight
    setEnabled(s_btnStop, c && !(stopped && halted) && (!stopped || !dBusy() || pendingResume));
    setEnabled(s_btnTracker, d.present);

    const char* hint = "";
    if (!on) hint = "";
    else if (!d.controls) hint = "Sterowanie niedostępne (brak klucza w tym buildzie)";
    else if (stopped && halted) hint = "Wznowienie po skasowaniu błędu na dozowniku";
    else if (stopped) hint = "Harmonogram wstrzymany";
    else if (d.state == DZ_HALTED) hint = "Kasowanie błędu tylko na dozowniku";
    lv_label_set_text(s_hint, hint);
}
}  // namespace

void build() {
    lv_obj_set_flex_flow(g.content, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(g.content, PAD, 0);
    s_sum = summary(g.content);

    lv_obj_t* body = box(g.content);
    lv_obj_set_width(body, lv_pct(100));
    lv_obj_set_flex_grow(body, 1);
    lv_obj_set_flex_flow(body, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(body, PAD, 0);

    // Day plan
    s_table = card(body);
    lv_obj_set_height(s_table, lv_pct(100));
    lv_obj_set_flex_grow(s_table, 1);
    lv_obj_add_flag(s_table, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(s_table, LV_DIR_VER);
    lv_obj_set_style_pad_row(s_table, 2, 0);
    lv_obj_t* head = tableRow(s_table);
    lv_obj_set_height(head, 26);
    lv_label_set_text(cell(head, COL_NAME, fonts().small, C_MUTED), "Kanał");
    lv_label_set_text(cell(head, COL_TODAY, fonts().small, C_MUTED), "Dziś");
    lv_label_set_text(cell(head, COL_DOSES + COL_FAILED + 8, fonts().small, C_MUTED), "Dawki");
    lv_label_set_text(cell(head, 0, fonts().small, C_MUTED), "Następna");
    for (int i = 0; i < DOSER_CHANNELS; i++) {
        Row& r = s_rows[i];
        r.obj = tableRow(s_table);
        r.name = cell(r.obj, COL_NAME, fonts().body, C_TEXT);
        lv_obj_t* tc = box(r.obj);
        lv_obj_set_size(tc, COL_TODAY, LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(tc, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_style_pad_row(tc, 2, 0);
        r.today = cell(tc, COL_TODAY, fonts().small, C_TEXT);
        r.bar = lv_bar_create(tc);
        lv_obj_set_size(r.bar, COL_TODAY - 10, 5);
        lv_bar_set_range(r.bar, 0, 100);
        lv_obj_set_style_bg_color(r.bar, color(C_SURFACE2), LV_PART_MAIN);
        lv_obj_set_style_bg_color(r.bar, color(C_OK), LV_PART_INDICATOR);
        r.doses = cell(r.obj, COL_DOSES, fonts().body, C_TEXT);
        r.failed = cell(r.obj, COL_FAILED, fonts().body, C_P1);
        r.next = cell(r.obj, 0, fonts().body, C_TEXT);
    }
    s_disabled = label(s_table, fonts().small, C_MUTED, "");
    lv_obj_set_style_pad_left(s_disabled, 4, 0);
    s_empty = label(s_table, fonts().body, C_MUTED, "");

    // Side: STOP / Resume, tracker
    lv_obj_t* side = box(body);
    lv_obj_set_size(side, SIDE_W, lv_pct(100));
    lv_obj_set_flex_flow(side, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(side, PAD, 0);
    s_btnTracker = button(side, LV_SYMBOL_LIST "\nTracker", &s_btnTrackerLabel);
    lv_obj_set_width(s_btnTracker, lv_pct(100));
    lv_obj_set_flex_grow(s_btnTracker, 1);
    lv_obj_set_style_text_align(s_btnTrackerLabel, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_add_event_cb(s_btnTracker, onTracker, LV_EVENT_CLICKED, nullptr);
    s_hint = label(side, fonts().small, C_MUTED, "");
    lv_obj_set_width(s_hint, lv_pct(100));
    lv_label_set_long_mode(s_hint, LV_LABEL_LONG_WRAP);
    s_btnStop = button(side, "", &s_btnStopLabel);
    lv_obj_set_size(s_btnStop, lv_pct(100), TOUCH_H);
    lv_obj_add_event_cb(s_btnStop, onStop, LV_EVENT_CLICKED, nullptr);

    refresh();
}

void refresh() {
    if (refreshSummary(s_sum)) {
        const DoserView& d = dv();
        int n = d.state == DZ_RUNNING ? nearestChannel(d) : -1;
        if (n >= 0) {
            char name[32], t[24], buf[80];
            chName(d, n, name, sizeof(name));
            fmtNext(d.ch[n].next, t, sizeof(t));
            snprintf(buf, sizeof(buf), "Następna: %s %s", name, t);
            lv_label_set_text(s_sum.right, buf);
        }
    }
    refreshTable();
    refreshControls();
}

}  // namespace doser

// ============================================================================
// Tracker: last values, new measurement from a numeric keypad
// ============================================================================

namespace doserTracker {

namespace {
Summary s_sum;
lv_obj_t* s_list = nullptr;
lv_obj_t* s_empty = nullptr;
lv_obj_t* s_rows[DOSER_PARAMS];
lv_obj_t* s_value[DOSER_PARAMS];
lv_obj_t* s_age[DOSER_PARAMS];
lv_obj_t* s_trend[DOSER_PARAMS];
lv_obj_t* s_name[DOSER_PARAMS];

int s_editTmpl = -1;
char s_entry[DOSER_ENTRY_LEN + 1];
lv_obj_t* s_entryLabel = nullptr;

const char* const KEYS[] = {"7", "8", "9", LV_SYMBOL_BACKSPACE, "\n",
                            "4", "5", "6", "-", "\n",
                            "1", "2", "3", ",", "\n",
                            "0", "C", ""};

void showEntry() {
    if (!s_entryLabel) return;
    const DoserParam& p = dv().params[s_editTmpl];
    char buf[48];
    snprintf(buf, sizeof(buf), "%s %s", s_entry[0] ? s_entry : "_", p.unit);
    lv_label_set_text(s_entryLabel, buf);
}

void onKey(lv_event_t* e) {
    lv_obj_t* m = (lv_obj_t*)lv_event_get_target(e);
    uint32_t id = lv_buttonmatrix_get_selected_button(m);
    if (id == LV_BUTTONMATRIX_BUTTON_NONE) return;
    const char* k = lv_buttonmatrix_get_button_text(m, id);
    size_t n = strlen(s_entry);
    if (strcmp(k, LV_SYMBOL_BACKSPACE) == 0) {
        if (n) s_entry[n - 1] = '\0';
    } else if (strcmp(k, "C") == 0) {
        s_entry[0] = '\0';
    } else if (strcmp(k, "-") == 0) {
        if (n == 0) strcpy(s_entry, "-");  // sign only first
    } else if (strcmp(k, ",") == 0) {
        if (!strchr(s_entry, ',') && n < DOSER_ENTRY_LEN) {
            if (n == 0 || (n == 1 && s_entry[0] == '-')) strcat(s_entry, "0");
            strcat(s_entry, ",");
        }
    } else if (n < DOSER_ENTRY_LEN) {
        strcat(s_entry, k);
    }
    showEntry();
}

void saveOk() {
    s_entryLabel = nullptr;
    char tmp[DOSER_ENTRY_LEN + 1];
    snprintf(tmp, sizeof(tmp), "%s", s_entry);
    char* c = strchr(tmp, ',');
    if (c) *c = '.';
    char* end = nullptr;
    float v = strtof(tmp, &end);
    if (!tmp[0] || strcmp(tmp, "-") == 0 || (end && *end)) {
        toast("Nie zapisano: niepoprawna wartość", Sev::P2);
        return;
    }
    if (!dCtl() || dBusy() || s_editTmpl < 0) return;
    g.cmd->doserParamAdd((uint8_t)s_editTmpl, v);
}

void onRow(lv_event_t* e) {
    int t = (int)(intptr_t)lv_event_get_user_data(e);
    const DoserView& d = dv();
    if (!d.params[t].used) return;
    if (!dCtl()) {
        toast(dOnline() ? "Wpis niedostępny (brak klucza w tym buildzie)" : "Dozownik offline — wpis niemożliwy", Sev::P2);
        return;
    }
    if (dBusy()) return;
    const DoserParam& p = d.params[t];
    s_editTmpl = t;
    s_entry[0] = '\0';
    char title[48];
    snprintf(title, sizeof(title), "%s — nowy pomiar", p.name);
    lv_obj_t* content = dialog(title, "Zapisz", saveOk);
    lv_obj_set_width(lv_obj_get_parent(content), 720);
    lv_obj_set_flex_flow(content, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(content, 16, 0);

    lv_obj_t* left = box(content);
    lv_obj_set_size(left, 300, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(left, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(left, 10, 0);
    char buf[96], v[16];
    if (p.hasLast) {
        fmtValue(p.last, v, sizeof(v));
        char ago[24];
        fmtAge(p.lastTime, ago, sizeof(ago));
        snprintf(buf, sizeof(buf), "Poprzednio: %s %s\n%s temu", v, p.unit, ago);
    } else {
        snprintf(buf, sizeof(buf), "Brak poprzednich pomiarów");
    }
    label(left, fonts().body, C_MUTED, buf);
    s_entryLabel = label(left, fonts().value, C_TEXT, "");
    label(left, fonts().small, C_MUTED, "Czas pomiaru nadaje dozownik.");
    showEntry();

    lv_obj_t* kb = lv_buttonmatrix_create(content);
    lv_buttonmatrix_set_map(kb, KEYS);
    lv_obj_set_size(kb, 340, 4 * 62);
    lv_obj_set_style_text_font(kb, fonts().title, 0);
    lv_obj_set_style_pad_all(kb, 4, 0);
    lv_obj_set_style_pad_gap(kb, 6, 0);
    lv_obj_set_style_border_width(kb, 0, 0);
    lv_obj_set_style_bg_opa(kb, LV_OPA_TRANSP, 0);
    lv_obj_set_style_bg_color(kb, color(C_SURFACE2), LV_PART_ITEMS);
    lv_obj_set_style_text_color(kb, color(C_TEXT), LV_PART_ITEMS);
    lv_obj_add_event_cb(kb, onKey, LV_EVENT_VALUE_CHANGED, nullptr);
}

void refreshRows() {
    const DoserView& d = dv();
    bool on = dOnline();
    int shown = 0;
    char buf[48], v[16], ago[24];
    for (int i = 0; i < DOSER_PARAMS; i++) {
        const DoserParam& p = d.params[i];
        setShown(s_rows[i], p.used);
        if (!p.used) continue;
        shown++;
        lv_label_set_text(s_name[i], p.name);
        if (p.hasLast) {
            fmtValue(p.last, v, sizeof(v));
            snprintf(buf, sizeof(buf), "%s %s", v, p.unit);
            fmtAge(p.lastTime, ago, sizeof(ago));
            char a2[32];
            snprintf(a2, sizeof(a2), "%s temu", ago);
            lv_label_set_text(s_age[i], a2);
        } else {
            snprintf(buf, sizeof(buf), "—");
            lv_label_set_text(s_age[i], "brak pomiarów");
        }
        lv_label_set_text(s_value[i], buf);
        lv_obj_set_style_text_color(s_value[i], color(on ? C_TEXT : C_OFFLINE), 0);
        const char* tr = "";
        if (p.hasLast && p.hasPrev) tr = p.last > p.prev ? LV_SYMBOL_UP : p.last < p.prev ? LV_SYMBOL_DOWN : "=";
        lv_label_set_text(s_trend[i], tr);
        setSent(s_rows[i], d.pending == DoserPending::Param && d.pendingParam == i);
    }
    const char* empty = "";
    if (!d.present) empty = "Czekam na status dozownika";
    else if (!d.paramsLoaded) empty = "Ładowanie listy parametrów…";
    else if (!shown) empty = "Brak parametrów — dodaj je w web GUI dozownika";
    lv_label_set_text(s_empty, empty);
    setShown(s_empty, empty[0] != '\0');
}
}  // namespace

void build() {
    lv_obj_set_flex_flow(g.content, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(g.content, PAD, 0);
    s_sum = summary(g.content);

    s_list = box(g.content);
    lv_obj_set_width(s_list, lv_pct(100));
    lv_obj_set_flex_grow(s_list, 1);
    lv_obj_set_flex_flow(s_list, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_style_pad_row(s_list, PAD, 0);
    lv_obj_set_style_pad_column(s_list, PAD, 0);
    lv_obj_add_flag(s_list, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(s_list, LV_DIR_VER);
    s_empty = label(s_list, fonts().body, C_MUTED, "");
    for (int i = 0; i < DOSER_PARAMS; i++) {
        lv_obj_t* r = card(s_list);
        s_rows[i] = r;
        lv_obj_set_size(r, (SCREEN_W - 2 * PAD - PAD) / 2, ROW_H);
        lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(r, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(r, 10, 0);
        lv_obj_set_style_border_color(r, color(C_ACCENT), 0);
        lv_obj_add_flag(r, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_bg_color(r, color(C_SURFACE2), LV_STATE_PRESSED);
        lv_obj_add_event_cb(r, onRow, LV_EVENT_CLICKED, (void*)(intptr_t)i);
        lv_obj_t* lcol = box(r);
        lv_obj_set_height(lcol, LV_SIZE_CONTENT);
        lv_obj_set_flex_grow(lcol, 1);
        lv_obj_set_flex_flow(lcol, LV_FLEX_FLOW_COLUMN);
        lv_obj_remove_flag(lcol, LV_OBJ_FLAG_CLICKABLE);
        s_name[i] = label(lcol, fonts().body, C_TEXT, "");
        lv_obj_set_size(s_name[i], lv_pct(100), lv_font_get_line_height(fonts().body));
        lv_label_set_long_mode(s_name[i], LV_LABEL_LONG_DOT);
        s_age[i] = label(lcol, fonts().small, C_MUTED, "");
        s_value[i] = label(r, fonts().title, C_TEXT, "");
        s_trend[i] = label(r, fonts().title, C_MUTED, "");
        lv_obj_set_width(s_trend[i], 24);
    }
    refresh();
}

void refresh() {
    if (refreshSummary(s_sum)) lv_label_set_text(s_sum.right, "Dotknij parametru, aby dodać pomiar");
    refreshRows();
}

}  // namespace doserTracker

void doserTileLines(const DoserView& d, char* line1, size_t n1, char* line2, size_t n2) {
    int n = nearestChannel(d);
    if (d.state == DZ_RUNNING && n >= 0) {
        char name[32], t[24];
        chName(d, n, name, sizeof(name));
        fmtNext(d.ch[n].next, t, sizeof(t));
        snprintf(line1, n1, "%s · %s", t, name);  // time first: a long name is cut, not the time
    } else {
        snprintf(line1, n1, "%s", d.state == DZ_RUNNING ? "brak zaplanowanych dawek" : "dozowanie wstrzymane");
    }
    unsigned done = 0, planned = 0;
    for (int i = 0; i < DOSER_CHANNELS; i++)
        if (d.ch[i].enabled && d.ch[i].valid) {
            done += d.ch[i].done;
            planned += d.ch[i].planned;
        }
    if (d.state == DZ_HALTED) snprintf(line2, n2, "Zatrzymany");
    else if (d.state == DZ_STOPPED) snprintf(line2, n2, "Wstrzymany · %u/%u dawek", done, planned);
    else snprintf(line2, n2, "%u/%u dawek dziś", done, planned);
}

}  // namespace gui

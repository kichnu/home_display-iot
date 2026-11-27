#pragma once
// Wire format of the doser ESP-NOW protocol (node dosing_system-iot ↔ this touch panel).
// Copied, not shared: the node keeps the same file (dosing_system-iot src/network/doser_proto.h) — keep both in sync.
// Plan: docs/PLAN_DOZOWNIK.md.
//
// Frame = FrameHdr + body + HMAC-SHA256 truncated to 16 B over (hdr + body).
// Key = SHA-256(KEY_CONTEXT + Wi-Fi password) — own context, so lamp, top-off, thermostat and doser
// frames never validate against each other.
//
// Stage Z3: DS_STATUS (broadcast) and the catalog (note texts, tracker templates with the last values).
// Stage Z6: commands DS_CMD / DS_ACK (STOP, RESUME, PARAM_ADD).

#include <stddef.h>
#include <stdint.h>

namespace doser {

constexpr uint16_t FRAME_MAGIC   = 0x5344;  // "DS" (bytes 44 53)
constexpr uint8_t  FRAME_VERSION = 1;
constexpr size_t   FRAME_MAX     = 250;     // ESP-NOW v1
constexpr size_t   TAG_LEN       = 16;
constexpr const char* KEY_CONTEXT = "DOSER-ESPNOW-v1:";

constexpr uint32_t STATUS_INTERVAL_MS = 5000;   // panel: 3 missed = offline
constexpr uint32_t STATUS_DEBOUNCE_MS = 300;    // change → status right away
constexpr uint32_t CATALOG_GAP_MS     = 30;     // between catalog pages sent in a row

constexpr uint8_t CHANNELS        = 8;
constexpr uint8_t NOTE_SLOTS      = 12;
constexpr uint8_t NOTE_TEXT_LEN   = 30;         // incl. terminator (29 B UTF-8)
constexpr uint8_t NOTES_PER_PAGE  = 6;
constexpr uint8_t PARAM_SLOTS     = 20;
constexpr uint8_t PARAMS_PER_PAGE = 5;
constexpr uint8_t NOTE_NONE       = 0xFF;       // ChStatus.note_idx: channel has no name

enum FrameType : uint8_t {
    FT_STATUS      = 1,   // node → broadcast, StatusBody
    FT_CMD         = 2,   // panel → node (unicast), CmdBody
    FT_ACK         = 3,   // node → panel (unicast), AckBody
    FT_CATALOG     = 4,   // node → broadcast: CatalogHdr + entries (after a change or a request)
    FT_CATALOG_REQ = 5,   // panel → node: CatalogReq
};

// Commands (stage Z6). The panel repeats a command every CMD_RETRY_MS, at most CMD_RETRIES times, with
// the same cmd_id; the node executes a cmd_id once and answers repeats with the stored ACK.
// A command must echo the cmd_nonce of the last status / ACK; the node draws a new nonce after every
// command it accepted (any result except STALE_NONCE), so a recorded frame is useless.
// Exception: STOP is executed also with a stale nonce (safety 0 — stopping can never do harm, and a
// panel that missed the last status must still stop the pumps); HMAC and the seq replay check still apply.
// The node checks every rule itself (same gate as its web API) — the panel only greys out buttons.
constexpr uint32_t CMD_RETRY_MS = 250;
constexpr uint8_t  CMD_RETRIES  = 8;

enum CmdCode : uint8_t {
    CMD_STOP      = 1,   // emergency stop: all pumps and the master relay off, scheduler off (FRAM)
    CMD_RESUME    = 2,   // master relay and scheduler on; refused while a critical error is latched
    CMD_PARAM_ADD = 3,   // new tracker measurement: tmpl + value, time from the node's RTC
};

enum AckResult : uint8_t {
    ACK_OK          = 0,
    ACK_HALTED      = 1,   // RESUME refused: critical error — clear it on the node / web GUI
    ACK_BAD_SLOT    = 2,   // template out of range or unused
    ACK_BAD_VALUE   = 3,   // NaN / inf
    ACK_FRAM_ERROR  = 4,
    ACK_BUSY        = 5,   // FRAM / user data busy — repeat later (new cmd_id)
    ACK_STALE_NONCE = 6,   // cmd_nonce does not match — nothing done
    ACK_BAD_CMD     = 7,   // unknown command / argument
};

// Doser state
enum DoserState : uint8_t {
    DS_RUNNING = 0,   // scheduler on
    DS_STOPPED = 1,   // STOP by the user (status, not an alarm)
    DS_HALTED  = 2,   // critical error latched — cleared only on the node / web GUI
};

// StatusBody.crit_error — same values as the node's CriticalErrorType
enum CritError : uint8_t {
    CE_NONE = 0, CE_PUMP_TIMEOUT = 4, CE_FRAM = 5, CE_RTC = 6, CE_UNKNOWN = 255,
};

// StatusBody.flags
constexpr uint8_t SF_STOPPED     = 0x01;  // STOP by the user active (also while DS_HALTED hides it)
constexpr uint8_t SF_TIME_VALID  = 0x80;  // utc is a real time

// ChStatus.flags
constexpr uint8_t CF_ENABLED     = 0x01;  // channel switched on in its config
constexpr uint8_t CF_VALID       = 0x02;  // config complete and valid (ChannelState CONFIGURED)
constexpr uint8_t CF_DOSING_DAY  = 0x04;  // today is one of the channel's days
constexpr uint8_t CF_DURATION    = 0x08;  // air pump: today / daily in seconds, not ml

#pragma pack(push, 1)
struct FrameHdr {
    uint16_t magic;
    uint8_t  version;
    uint8_t  type;
    uint32_t boot_id;          // random at every boot
    uint32_t seq;              // increases within boot_id — replay rejection
};

struct ChStatus {              // 14 B
    uint8_t  flags;            // CF_*
    uint8_t  note_idx;         // selected note = channel name, NOTE_NONE = no name
    uint8_t  done;             // events completed today
    uint8_t  planned;          // events planned today (0 on a day off or when disabled)
    uint8_t  failed;           // events failed today (also a dose cut by STOP) → DOSE_FAILED
    uint8_t  reserved;
    uint16_t today_x10;        // dosed today, ml × 10 (CF_DURATION: s × 10)
    uint16_t daily_x10;        // daily dose, ml × 10 (CF_DURATION: s × 10)
    uint32_t next_utc;         // start of the next scheduled dose (UTC), 0 = none in the next 7 days
};

struct StatusBody {
    char     name[32];         // device name from provisioning
    char     fw[12];
    uint32_t ip;
    uint32_t utc;              // 0 = no valid time
    uint32_t cmd_nonce;        // commands must echo it (stage Z6)
    uint8_t  state;            // DoserState
    uint8_t  crit_error;       // CritError
    uint8_t  crit_channel;     // channel of a pump timeout
    uint8_t  flags;            // SF_*
    uint8_t  hw_fault;         // HW_FAULT_* bits failing now (FRAM 0x01, RTC 0x02)
    uint8_t  active_channel;   // pump running now, 0xFF = none
    uint8_t  active_event_hour;// scheduled event of the running pump (0 = manual / calibration)
    uint8_t  reserved;
    uint16_t active_left_s;    // seconds left of the running pump
    uint16_t notes_rev;        // changes with every note change — panel fetches the notes catalog
    uint16_t params_rev;       // changes with every tracker change — panel fetches the params catalog
    ChStatus ch[CHANNELS];
};

// Catalog page. Entries follow the header: NoteEntry × count or ParamEntry × count.
enum CatalogPart : uint8_t { CAT_NOTES = 1, CAT_PARAMS = 2 };

struct CatalogHdr {
    uint8_t  part;             // CatalogPart
    uint8_t  page;             // 0-based; first slot = page × per-page count
    uint8_t  pages;            // pages of this part
    uint8_t  count;            // entries in this page
    uint16_t rev;              // notes_rev / params_rev the page was built from
};

struct NoteEntry {
    char text[NOTE_TEXT_LEN];  // UTF-8, empty = free slot
};

constexpr uint8_t PF_USED     = 0x01;  // template slot in use
constexpr uint8_t PF_HAS_LAST = 0x02;  // last / last_utc valid
constexpr uint8_t PF_HAS_PREV = 0x04;  // prev valid

struct ParamEntry {            // 41 B
    char     name[20];
    char     unit[8];
    uint8_t  flags;            // PF_*
    float    last;             // newest measurement
    uint32_t last_utc;
    float    prev;             // the one before it (trend arrow)
};

struct CmdBody {                // 16 B
    uint32_t cmd_id;           // non-zero, new for every command (repeats keep it)
    uint32_t cmd_nonce;        // from the last status / ACK
    uint8_t  cmd;              // CmdCode
    uint8_t  tmpl;             // PARAM_ADD: template slot
    uint8_t  reserved[2];
    float    value;            // PARAM_ADD: measurement
};

struct AckBody {                // 16 B
    uint32_t cmd_id;
    uint32_t cmd_nonce;        // current nonce after this command (next command may use it at once)
    uint8_t  cmd;              // CmdCode
    uint8_t  result;           // AckResult
    uint8_t  state;            // DoserState when answering — STOP / RESUME finish in the node's loop(), so
                               // RESUME still shows the stop here; the next status has the result
    uint8_t  flags;            // StatusBody flags after the command (SF_STOPPED)
    uint16_t params_rev;       // PARAM_ADD: tracker revision with the new record
    uint16_t reserved;
};

struct CatalogReq {
    uint8_t part;              // CatalogPart
    uint8_t page;              // 0xFF = all pages
};
#pragma pack(pop)

constexpr uint8_t NOTE_PAGES  = NOTE_SLOTS / NOTES_PER_PAGE;
constexpr uint8_t PARAM_PAGES = PARAM_SLOTS / PARAMS_PER_PAGE;

static_assert(sizeof(FrameHdr) == 12, "FrameHdr size");
static_assert(sizeof(ChStatus) == 14, "ChStatus size");
static_assert(sizeof(StatusBody) == 182, "StatusBody size");
static_assert(sizeof(FrameHdr) + sizeof(StatusBody) + TAG_LEN <= FRAME_MAX, "status frame too long");
static_assert(sizeof(ParamEntry) == 41, "ParamEntry size");
static_assert(sizeof(CmdBody) == 16, "CmdBody size");
static_assert(sizeof(AckBody) == 16, "AckBody size");
static_assert(sizeof(FrameHdr) + sizeof(CatalogHdr) + NOTES_PER_PAGE * sizeof(NoteEntry) + TAG_LEN <= FRAME_MAX,
              "notes page too long");
static_assert(sizeof(FrameHdr) + sizeof(CatalogHdr) + PARAMS_PER_PAGE * sizeof(ParamEntry) + TAG_LEN <= FRAME_MAX,
              "params page too long");
static_assert(NOTE_SLOTS % NOTES_PER_PAGE == 0 && PARAM_SLOTS % PARAMS_PER_PAGE == 0, "whole pages");

}  // namespace doser

#pragma once
// Doser node (dosing_system-iot) over ESP-NOW — status and catalog listener (stage Z3), commands (stage Z6).
// The lamp listener owns the ESP-NOW receive callback and hands over frames with the doser magic
// (handleFrame); here: HMAC with the doser key, replay check, last status, catalog copy (note texts =
// channel names, tracker templates with the last values), Serial log on change.
// Catalog: the node broadcasts it after a change; the panel asks for a part (DS_CATALOG_REQ) when its
// copy is missing or older than notes_rev / params_rev in the status.
// Commands (stage Z6): DS_CMD by unicast with the node's current cmd_nonce, repeated every CMD_RETRY_MS
// (at most CMD_RETRIES times) with the same cmd_id until DS_ACK. One command at a time.
// Plan: docs/PLAN_DOZOWNIK.md.

#include <stddef.h>
#include <stdint.h>
#include <time.h>

#include "doser_proto.h"

namespace doser {

constexpr uint32_t OFFLINE_MS = 3 * STATUS_INTERVAL_MS;  // 3 missed statuses = DOSER_OFFLINE
constexpr uint32_t CATALOG_RETRY_MS = 2000;               // catalog request repeat while incomplete

struct Stats {
    bool enabled;       // key derived
    uint32_t rxOk;
    uint32_t rxBadFormat;
    uint32_t rxBadTag;
    uint32_t rxReplay;
    uint32_t rxCatalog;  // catalog pages accepted
    uint32_t txReq;      // catalog requests sent
    uint32_t txCmd;      // command frames sent (incl. repeats)
    uint32_t txFail;
};

struct Node {
    bool have;          // at least one valid status
    uint8_t mac[6];
    StatusBody st;
    uint32_t lastMs;    // last valid status
    time_t lastUtc;     // wall clock of the last status (0 while the panel has no time)
    uint32_t count;
    int8_t rssi;
};

struct Catalog {
    NoteEntry notes[NOTE_SLOTS];
    ParamEntry params[PARAM_SLOTS];
    uint16_t notePageRev[NOTE_PAGES];
    uint16_t paramPageRev[PARAM_PAGES];
    uint8_t notePagesHave;   // bit = page received
    uint8_t paramPagesHave;
};

enum class CmdState : uint8_t { Idle, Waiting, Acked, NoAck };

struct Command {
    CmdState state;
    CmdBody body;
    uint8_t tries;
    uint32_t lastMs;
    AckBody ack;         // with CmdState::Acked
    uint32_t finished;   // +1 every time a command ends (ACK or no ACK)
};

void begin();  // derives the key; ESP-NOW itself is started by lamps::begin()
void update(); // every loop() iteration: catalog requests, command repeats
void handleFrame(const uint8_t* mac, int8_t rssi, const uint8_t* data, size_t len);  // loop() context

// false: no key, node offline / unknown, or a command still waiting for its ACK.
// STOP replaces a command still waiting (safety 0: it must never wait behind another one).
bool sendCommand(uint8_t cmd, uint8_t tmpl = 0, float value = 0);
const Command& command();
const char* cmdName(uint8_t cmd);
const char* ackName(uint8_t result);

// Serial tests (stage Z6): repeat the last command with the same cmd_id (lost ACK — node must not
// execute it again), or with a new cmd_id and the old nonce (recorded command — STALE_NONCE)
bool testRepeatLast();
bool testStaleNonce();

const Node& node();
bool online();  // status within OFFLINE_MS
const Catalog& catalog();
bool notesCurrent();   // every notes page at the status notes_rev
bool paramsCurrent();  // every params page at the status params_rev
// Channel name = selected note text; nullptr when the channel has none or the catalog is not here yet
const char* channelName(uint8_t ch);
const Stats& stats();
void printStatus();  // Serial

}  // namespace doser

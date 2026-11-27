#pragma once
// Mock data for the GUI simulator: lamp group, other nodes, alarms derived like the panel will do,
// commands answered after a delay. State toggles from the keyboard (see Mock::help()).

#include <stdint.h>

#include "gui/model.h"

class Mock : public gui::Commands {
public:
    gui::Model model = {};

    void init();
    void tick(uint32_t nowMs);  // main loop
    void key(char k);
    static void help();

    void setMode(uint8_t mode) override;
    void activateProgram(uint64_t id) override;
    void refreshPrograms() override;
    void topoffSetAuto(bool on) override;
    void topoffPortions(uint8_t n) override;
    void topoffStop() override;
    void topoffReset() override;
    void topoffSetLimit(uint16_t ml) override;
    void thermoSetAuto(bool on) override;
    void thermoMute() override;
    void thermoSensorReset() override;
    void thermoHeater(bool on) override;
    void thermoFan(uint8_t pct) override;
    void doserStop() override;
    void doserResume() override;
    void doserParamAdd(uint8_t tmpl, float value) override;

private:
    void derive();  // group state + alarms from the raw state, bumps model.version
    void fillPrograms();
    const char* programName(uint64_t id) const;
    void topoffInit();
    void topoffTick(uint32_t nowMs);  // pump cycle, manual session, command answers
    void topoffDerive();              // zone, portions, status, alarms, tile
    void topoffSend(gui::TopoffPending p);
    void thermoInit();
    void thermoTick(uint32_t nowMs);  // Service Mode countdown, command answers
    void thermoDerive();              // heater / fan / state in Auto, alarms, status, tile
    void thermoSend(gui::ThermoPending p);
    void doserInit();
    void doserTick(uint32_t nowMs);   // running dose, command answers
    void doserDerive();               // state from the raw flags
    void doserSend(gui::DoserPending p);

    // Raw state the keys toggle
    bool offline_[2] = {false, false};
    time_t offlineSince_[2] = {0, 0};
    time_t since_[40] = {};
    // Doser raw state
    bool doserCrit_ = false;       // pump timeout latched (key 5)
    bool doserOffline_ = false;    // key c
    bool doserStopped_ = false;
    uint32_t doserDoseEndMs_ = 0;  // running dose (key a)
    uint32_t doserCmdDueMs_ = 0;
    float doserPendingValue_ = 0;
    // Top-off raw state
    bool topoffOffline_ = false;
    int topoffLevel_ = 0;          // index into the level steps (key 6)
    bool topoffEstimated_ = false;
    bool topoffDailyLimit_ = false;
    bool topoffLowLatched_ = false;
    uint32_t topoffCmdDueMs_ = 0;
    uint32_t topoffPhaseMs_ = 0;   // manual portion / pump cycle phase end
    bool topoffPause_ = false;     // manual session: pause between portions
    uint32_t topoffServiceMs_ = 0; // Service Mode start
    // Thermostat raw state
    bool thermoOffline_ = false;
    int thermoTempStep_ = 1;       // index into the temperature steps (key t)
    bool thermoSensorCause_ = false;  // sensor broken (key f); latched fault until reset
    bool thermoSensorLatched_ = false;
    bool thermoHw_ = false;        // hardware fault (key g)
    bool thermoTrend_ = false;     // heater ineffective warning (key r)
    uint32_t thermoCmdDueMs_ = 0;
    uint32_t thermoServiceMs_ = 0; // Service Mode start
    bool rejectNext_ = false;
    bool slowPrograms_ = false;

    // Command in flight
    uint32_t cmdDueMs_ = 0;
    uint32_t programsDueMs_ = 0;
    uint32_t lastHbMs_ = 0;
    uint32_t nowMs_ = 0;
};

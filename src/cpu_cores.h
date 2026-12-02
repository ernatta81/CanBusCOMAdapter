#pragma once

#include <stddef.h>
#include <stdint.h>

#include "config.h"

// Core placement (config.h: CAN_CORE, SYSTEM_CORE).
//
// Every task of the firmware, framework and libraries included, is created
// through a linker wrapper of xTaskCreatePinnedToCore (platformio.ini:
// -Wl,--wrap). The wrapper pins every task to SYSTEM_CORE except the CAN task
// and the ESP-IDF inter-processor-call task of CAN_CORE, which flash writes need
// there. Task affinity cannot change after creation in ESP-IDF 4.4, so the
// placement holds for the task's whole life.
//
// snapshot() reports what actually runs where: the tasks and the interrupt
// sources routed to CAN_CORE (read back from the interrupt matrix).
namespace cpucores {

constexpr size_t kMaxTasks = 40;

struct TaskInfo {
    char name[16];
    int8_t core;        // core the task is pinned to, -1 = either core
    uint8_t priority;   // at creation
};

struct Snapshot {
    TaskInfo tasks[kMaxTasks];   // running tasks, idle tasks included
    size_t taskCount;
    bool canTaskOnCore;          // the CAN task exists and is pinned to CAN_CORE
    int8_t canIrqCore;           // core the TWAI interrupt goes to, -1 = driver not installed
    char foreign[96];            // other tasks and interrupt sources found on CAN_CORE

    // CAN_CORE runs the CAN task, its interrupt and kernel housekeeping only.
    bool exclusive() const { return canTaskOnCore && canIrqCore != SYSTEM_CORE && foreign[0] == '\0'; }
};

// Fills out. Takes a short kernel lock per task; fine for a status poll.
void snapshot(Snapshot& out);

}  // namespace cpucores

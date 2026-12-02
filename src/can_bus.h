#pragma once

#include <freertos/FreeRTOS.h>
#include <stddef.h>

#include "can_types.h"

// Owner of the ESP32-S3 TWAI controller.
//
// A single FreeRTOS task performs every twai_* call (install, start, transmit,
// receive, alerts, recovery, uninstall), so no driver call can ever race with
// an uninstall. Other tasks talk to it only through queues.
namespace canbus {

bool begin(int txPin, int rxPin);

// Install and start the controller with this configuration (closing it first
// if it was open). Blocks until done.
bool open(const CanConfig& cfg);

// Stop and uninstall the controller. Blocks until done.
void close();

bool isOpen();

// Queue a frame for transmission. Non-blocking; false if the channel is
// closed, in listen-only mode or the queue is full.
bool send(const CanFrame& frame);

// Free slots in the transmit queue.
size_t txSpace();

// Frames taken from the transmit queue so far (sent or dropped). While it
// keeps changing, the bus is accepting frames.
uint32_t txProgress();

// Frames waiting for the host, and the size of that queue.
size_t rxQueued();
size_t rxCapacity();

// Frames received from the bus, oldest first.
bool peekRx(CanRxFrame& out, TickType_t wait);
void popRx();

CanStatus status();

// Lawicel 'F' flags accumulated since the last call.
uint8_t takeLawicelFlags();

void resetCounters();

}  // namespace canbus

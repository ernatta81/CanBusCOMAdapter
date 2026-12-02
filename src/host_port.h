#pragma once

#include <stddef.h>
#include <stdint.h>

// USB CDC virtual COM port towards the PC.
//
// Only one task (the adapter task) may read or write. Writes never block:
// callers check writeSpace() first and only write what fits.
namespace hostport {

void begin();

// A PC is attached to the USB port (it may still have the COM port closed).
bool connected();

// Bytes waiting in the receive buffer, and its size.
size_t available();
size_t rxCapacity();

// True if the PC is held off (USB NAK) while the receive buffer is full, so
// unread data is never lost. False if the port driver drops bytes once its
// buffer is full (HWCDC and Arduino USBCDC queues).
bool flowControlled();

// Non-blocking read; returns the number of bytes copied.
size_t read(uint8_t* buf, size_t max);

// Bytes that can be written right now without blocking.
size_t writeSpace();

// Write n bytes; n must not exceed writeSpace().
size_t write(const uint8_t* data, size_t n);

// Throw away output the PC has not read (it stopped reading, e.g. port closed).
void discardPending();

}  // namespace hostport

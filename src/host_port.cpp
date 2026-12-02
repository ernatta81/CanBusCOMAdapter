#include "host_port.h"

#include <Arduino.h>

#include "config.h"

#if defined(HOST_PORT_CH340) && HOST_PORT_CH340
// ---------------------------------------------------------------------------
// Emulated WCH CH340 on the USB-OTG port (TinyUSB, see ch340_usb.c). Windows
// shows "USB-SERIAL CH340 (COMx)" with the WCH CH341SER driver.
// ---------------------------------------------------------------------------
#if ARDUINO_USB_MODE
#error "HOST_PORT_CH340 needs -DARDUINO_USB_MODE=0 and -DARDUINO_USB_CDC_ON_BOOT=0"
#endif
#include "ch340_usb.h"

namespace hostport {

namespace {
uint8_t s_rxBuf[HOST_RX_BUFFER_SIZE];
uint8_t s_txBuf[HOST_TX_BUFFER_SIZE];
}  // namespace

void begin() { ch340_begin(s_rxBuf, sizeof(s_rxBuf), s_txBuf, sizeof(s_txBuf)); }

bool connected() { return ch340_ready(); }

size_t available() { return ch340_available(); }

size_t rxCapacity() { return HOST_RX_BUFFER_SIZE; }

// The OUT endpoint is re-armed only while the FIFO has room for a packet.
bool flowControlled() { return true; }

size_t read(uint8_t* buf, size_t max) { return ch340_read(buf, max); }

// 0 while the device is not configured or the bus is suspended, and stops
// growing while the PC does not read: adapter.cpp then discards the backlog.
size_t writeSpace() { return ch340_write_space(); }

size_t write(const uint8_t* data, size_t n) { return ch340_write(data, n); }

// Up to 1023 bytes already handed to the USB endpoint cannot be recalled.
void discardPending() { ch340_discard_tx(); }

}  // namespace hostport

#elif ARDUINO_USB_MODE
// ---------------------------------------------------------------------------
// USB-Serial/JTAG (HWCDC). 'Serial' is the HWCDC instance.
// ---------------------------------------------------------------------------
namespace hostport {

void begin() {
    // Buffer sizes must be set before begin(). The TX ring is drained by the
    // USB interrupt, so display work never stalls the output.
    Serial.setRxBufferSize(HOST_RX_BUFFER_SIZE);
    Serial.setTxBufferSize(HOST_TX_BUFFER_SIZE);
    // Never 0 on Arduino-ESP32 2.0.17 (counter underflow in HWCDC::write).
    Serial.setTxTimeoutMs(5);
    Serial.begin();
}

// USB start-of-frame packets seen recently (no side effects, unlike isConnected()).
bool connected() { return HWCDC::isPlugged(); }

size_t available() {
    const int avail = Serial.available();
    return avail > 0 ? (size_t)avail : 0;
}

size_t rxCapacity() { return HOST_RX_BUFFER_SIZE; }

// The HWCDC interrupt empties the endpoint FIFO and drops what the queue
// cannot take.
bool flowControlled() { return false; }

size_t read(uint8_t* buf, size_t max) {
    const size_t avail = available();
    if (avail == 0) return 0;
    return Serial.read(buf, avail < max ? avail : max);
}

size_t writeSpace() {
    const int space = Serial.availableForWrite();
    return space > 0 ? (size_t)space : 0;
}

size_t write(const uint8_t* data, size_t n) { return Serial.write(data, n); }

// HWCDC::flush() gives up after the TX timeout when nothing drains, marks the
// link as disconnected and empties the ring buffer.
void discardPending() { Serial.flush(); }

}  // namespace hostport

#else
// ---------------------------------------------------------------------------
// TinyUSB CDC. 'Serial' is the USBCDC instance, started before setup().
// Writes go straight to TinyUSB: USBCDC::write() refuses to send while the
// host has not asserted DTR, and some PC tools never assert it.
// ---------------------------------------------------------------------------
#include "tusb.h"

namespace hostport {

void begin() {
    // Serial.begin() and USB.begin() already ran before setup(). The RX buffer
    // is not resized here: that would race with the TinyUSB task. The default
    // 256-byte queue is enough: the TinyUSB task waits up to 10 ms per byte
    // for space and the adapter task drains the queue every millisecond.
}

bool connected() { return tud_ready(); }

size_t available() {
    const int avail = Serial.available();
    return avail > 0 ? (size_t)avail : 0;
}

size_t rxCapacity() { return 256; }   // USBCDC default queue size

// USBCDC::_onRX() drops bytes after waiting 10 ms for queue space.
bool flowControlled() { return false; }

size_t read(uint8_t* buf, size_t max) {
    const size_t avail = available();
    if (avail == 0) return 0;
    return Serial.read(buf, avail < max ? avail : max);
}

size_t writeSpace() {
    if (!tud_ready()) return 0;
    return tud_cdc_n_write_available(0);
}

size_t write(const uint8_t* data, size_t n) {
    if (!tud_ready()) return 0;
    const uint32_t w = tud_cdc_n_write(0, data, n);
    tud_cdc_n_write_flush(0);
    return w;
}

void discardPending() { tud_cdc_n_write_clear(0); }

}  // namespace hostport
#endif

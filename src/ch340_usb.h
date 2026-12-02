#pragma once

// WCH CH340 (USB 1A86:7523) device emulation on the ESP32-S3 USB-OTG port.
// Arduino-ESP32 2.0.17 in TinyUSB mode (-DARDUINO_USB_MODE=0), compiled only
// when -DHOST_PORT_CH340=1.
//
// One task reads and one task writes; every function is non-blocking.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Installs the CH340 descriptors and class driver and starts the USB stack.
// Call once, before anything else uses USB. The buffers must stay valid
// forever; sizes up to 32768 bytes.
bool ch340_begin(uint8_t* rx_buf, uint16_t rx_size, uint8_t* tx_buf, uint16_t tx_size);

bool ch340_ready(void);                       // configured and not suspended

size_t ch340_available(void);                 // bytes received from the PC
size_t ch340_read(uint8_t* buf, size_t max);

size_t ch340_write_space(void);               // 0 while not ready
size_t ch340_write(const uint8_t* data, size_t n);   // returns bytes accepted
void ch340_discard_tx(void);                  // drops bytes not yet handed to USB

// Line settings last written by the host driver (informational only).
uint32_t ch340_baud(void);                    // decoded from regs 0x12/0x13
uint8_t ch340_lcr(void);                      // reg 0x18 (0xC3 = 8N1)
bool ch340_dtr(void);
bool ch340_rts(void);

#ifdef __cplusplus
}
#endif

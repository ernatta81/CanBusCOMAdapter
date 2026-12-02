// WCH CH340 (1A86:7523) device emulation for Arduino-ESP32 2.0.17, TinyUSB mode.
//
// How it hooks into the core (esp32-hal-tinyusb.c / libarduino_tinyusb.a, TinyUSB 0.16):
//  * tud_descriptor_device_cb / tud_descriptor_configuration_cb are weak in the core
//    (esp32-hal-tinyusb.c:270,279) and are replaced here by the exact CH340 layout.
//    The core's tud_descriptor_string_cb stays (index 2 = product_name).
//  * The core's tud_vendor_control_xfer_cb (esp32-hal-tinyusb.c:333) passes every vendor
//    request to the weak tinyusb_vendor_control_request_cb when WebUSB is off -> below.
//  * TinyUSB's own vendor driver cannot open an interface with an interrupt endpoint
//    (usbd_open_edpt_pair() accepts BULK only), so an application class driver is
//    registered through the weak usbd_app_driver_get_cb (usbd_pvt.h:58). Application
//    drivers are tried before the built-in ones.
//
// Protocol references: Linux drivers/usb/serial/ch341.c, FreeBSD uchcom.c, the WCH vendor
// Linux driver, and a USBPcap trace of a genuine CH340 on the Windows CH341SER driver.

#if defined(HOST_PORT_CH340) && HOST_PORT_CH340 && !ARDUINO_USB_MODE

#include <string.h>

#include "sdkconfig.h"
#include "esp32-hal.h"
#include "esp32-hal-tinyusb.h"
#include "device/usbd_pvt.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "ch340_usb.h"

// ---------------------------------------------------------------- options
// Genuine CH340G: bcdDevice 2.54 with product string "USB2.0-Serial" (CH340C/E: 2.64,
// "USB Serial"). Keep bit 15 clear (driver feature mode) and never use 0x8234: the
// CH343SER INF claims USB\VID_1A86&PID_7523&REV_8234.
#ifndef CH340_BCD_DEVICE
#define CH340_BCD_DEVICE 0x0254
#endif
#ifndef CH340_PRODUCT
#define CH340_PRODUCT "USB2.0-Serial"
#endif
// Reply to request 0x5F. >= 0x30: line control through register 0x18 only.
#ifndef CH340_CHIP_VERSION
#define CH340_CHIP_VERSION 0x31
#endif
// A genuine CH340 STALLs "read register 0x2C" (Windows driver sends 95 2C2C at every
// line setup and carries on). 0 = answer it from the register file instead.
#ifndef CH340_STALL_REG2C_READ
#define CH340_STALL_REG2C_READ 1
#endif
// Modem inputs reported as active: CTS 0x01, DSR 0x02, RI 0x04, DCD 0x08.
#ifndef CH340_MODEM_INPUTS
#define CH340_MODEM_INPUTS 0x0B
#endif
// Reboot into the ROM USB loader when the host drops DTR at ~1200 baud.
#ifndef CH340_REBOOT_ON_1200
#define CH340_REBOOT_ON_1200 1
#endif

// ---------------------------------------------------------------- descriptors
#define CH340_VID 0x1A86
#define CH340_PID 0x7523
#define EP_DATA_IN 0x82
#define EP_DATA_OUT 0x02
#define EP_INT_IN 0x81
// Bulk packet size. A genuine CH340 uses 32. 64 halves the packet overhead,
// but the Windows CH341SER driver was only ever seen with 32: experimental.
#ifndef CH340_BULK_MPS
#define CH340_BULK_MPS 32
#endif
#if CH340_BULK_MPS != 32 && CH340_BULK_MPS != 64
#error "CH340_BULK_MPS must be 32 or 64"
#endif
#define BULK_MPS CH340_BULK_MPS
#define INT_MPS 8
// Bytes per bulk IN transfer (up to 32 packets). Each transfer costs a round
// trip through the TinyUSB task before the next one is armed, so small
// transfers cap the throughput well below what a busy 1 Mbit/s bus produces.
#define IN_XFER_MAX 1024

static const tusb_desc_device_t s_device_desc = {
    .bLength = sizeof(tusb_desc_device_t),
    .bDescriptorType = TUSB_DESC_DEVICE,
    .bcdUSB = 0x0110,               // < 0x0201: the host never asks for the core's BOS
    .bDeviceClass = 0xFF,           // vendor specific, no composite parent
    .bDeviceSubClass = 0x00,
    .bDeviceProtocol = 0x00,
    .bMaxPacketSize0 = CFG_TUD_ENDPOINT0_SIZE,   // 64, fixed by the prebuilt stack
    .idVendor = CH340_VID,
    .idProduct = CH340_PID,
    .bcdDevice = CH340_BCD_DEVICE,
    .iManufacturer = 0x00,
    .iProduct = 0x02,               // core string table slot 2
    .iSerialNumber = 0x00,          // none, like the real chip
    .bNumConfigurations = 0x01,
};

#define CONFIG_LEN (9 + 9 + 3 * 7)
static const uint8_t s_config_desc[CONFIG_LEN] = {
    // 1 interface, value 1, no string, bus powered, 96 mA (bMaxPower 0x40 changes the
    // Windows driver's default chip version, so avoid it)
    9, TUSB_DESC_CONFIGURATION, U16_TO_U8S_LE(CONFIG_LEN), 1, 1, 0, 0x80, 0x30,
    // interface 0, 3 endpoints, class FF / subclass 01 / protocol 02
    9, TUSB_DESC_INTERFACE, 0, 0, 3, 0xFF, 0x01, 0x02, 0,
    7, TUSB_DESC_ENDPOINT, EP_DATA_IN, TUSB_XFER_BULK, U16_TO_U8S_LE(BULK_MPS), 0,
    7, TUSB_DESC_ENDPOINT, EP_DATA_OUT, TUSB_XFER_BULK, U16_TO_U8S_LE(BULK_MPS), 0,
    7, TUSB_DESC_ENDPOINT, EP_INT_IN, TUSB_XFER_INTERRUPT, U16_TO_U8S_LE(INT_MPS), 1,
};

uint8_t const* tud_descriptor_device_cb(void) { return (uint8_t const*)&s_device_desc; }

uint8_t const* tud_descriptor_configuration_cb(uint8_t index) {
    (void)index;
    return s_config_desc;
}

// ---------------------------------------------------------------- state
typedef struct {
    uint8_t ep_in, ep_out, ep_int;   // 0 until SET_CONFIGURATION
} ch340_eps_t;

static ch340_eps_t s_ep;
static tu_fifo_t s_rx_ff, s_tx_ff;
static osal_mutex_def_t s_rx_wr_mtx, s_rx_rd_mtx, s_tx_wr_mtx, s_tx_rd_mtx;
static CFG_TUSB_MEM_ALIGN uint8_t s_out_buf[BULK_MPS];
static CFG_TUSB_MEM_ALIGN uint8_t s_in_buf[IN_XFER_MAX];

static uint8_t s_reg[256];          // emulated chip registers
static volatile uint32_t s_baud;
static volatile uint8_t s_mcr;      // DTR 0x20, RTS 0x40 (set = asserted)
static volatile bool s_reboot_pending;

// ---------------------------------------------------------------- data path
static void prep_out(void) {
    if (!s_ep.ep_out) return;
    if (!usbd_edpt_claim(0, s_ep.ep_out)) return;        // already armed
    // One packet per transfer: a full 32-byte packet completes it at once.
    if (tu_fifo_remaining(&s_rx_ff) < BULK_MPS ||
        !usbd_edpt_xfer(0, s_ep.ep_out, s_out_buf, BULK_MPS)) {
        usbd_edpt_release(0, s_ep.ep_out);               // re-armed by ch340_read()
    }
}

static void flush_in(void) {
    if (!s_ep.ep_in || !tud_ready()) return;
    if (!usbd_edpt_claim(0, s_ep.ep_in)) return;          // transfer in flight
    uint16_t n = tu_fifo_count(&s_tx_ff);
    if (n > IN_XFER_MAX) n = IN_XFER_MAX;
    // A real CH340 never sends zero-length packets, and a host read larger than
    // 32 bytes only completes on a short packet. So every transfer ends with one.
    if (n >= BULK_MPS && n % BULK_MPS == 0) n--;
    if (n) n = tu_fifo_read_n(&s_tx_ff, s_in_buf, n);
    if (n && usbd_edpt_xfer(0, s_ep.ep_in, s_in_buf, n)) return;
    usbd_edpt_release(0, s_ep.ep_in);
}

static void ch340d_init(void) {
    tu_memclr(&s_ep, sizeof(s_ep));
}

static void ch340d_reset(uint8_t rhport) {
    (void)rhport;
    tu_memclr(&s_ep, sizeof(s_ep));
    tu_fifo_clear(&s_rx_ff);
    tu_fifo_clear(&s_tx_ff);
}

static uint16_t ch340d_open(uint8_t rhport, tusb_desc_interface_t const* itf, uint16_t max_len) {
    TU_VERIFY(itf->bInterfaceClass == TUSB_CLASS_VENDOR_SPECIFIC && itf->bInterfaceNumber == 0, 0);
    uint16_t len = tu_desc_len(itf);
    uint8_t const* p = tu_desc_next(itf);
    uint8_t found = 0;
    while (found < itf->bNumEndpoints && len < max_len) {
        if (tu_desc_type(p) == TUSB_DESC_ENDPOINT) {
            tusb_desc_endpoint_t const* ep = (tusb_desc_endpoint_t const*)p;
            TU_ASSERT(usbd_edpt_open(rhport, ep), 0);
            if (tu_edpt_dir(ep->bEndpointAddress) == TUSB_DIR_OUT) {
                s_ep.ep_out = ep->bEndpointAddress;
            } else if (ep->bmAttributes.xfer == TUSB_XFER_INTERRUPT) {
                s_ep.ep_int = ep->bEndpointAddress;      // never armed: the host gets NAKs
            } else {
                s_ep.ep_in = ep->bEndpointAddress;
            }
            found++;
        }
        len += tu_desc_len(p);
        p = tu_desc_next(p);
    }
    prep_out();
    flush_in();
    return len;
}

static bool ch340d_control_xfer_cb(uint8_t rhport, uint8_t stage, tusb_control_request_t const* req) {
    (void)rhport; (void)stage; (void)req;
    return false;   // no class requests on a CH340 (vendor requests arrive elsewhere)
}

static bool ch340d_xfer_cb(uint8_t rhport, uint8_t ep_addr, xfer_result_t result, uint32_t xferred) {
    (void)rhport; (void)result;
    if (ep_addr == s_ep.ep_out) {
        tu_fifo_write_n(&s_rx_ff, s_out_buf, (uint16_t)xferred);
        prep_out();
    } else if (ep_addr == s_ep.ep_in) {
        // Only if ch340_discard_tx() raced with flush_in() can a transfer end on a full
        // packet; terminate it with a ZLP when nothing else follows.
        if (xferred && xferred % BULK_MPS == 0 && tu_fifo_empty(&s_tx_ff) &&
            usbd_edpt_claim(0, s_ep.ep_in)) {
            if (!usbd_edpt_xfer(0, s_ep.ep_in, NULL, 0)) usbd_edpt_release(0, s_ep.ep_in);
            return true;
        }
        flush_in();
    } else if (ep_addr != s_ep.ep_int) {
        return false;
    }
    return true;
}

static const usbd_class_driver_t s_ch340_driver = {
#if CFG_TUSB_DEBUG >= 2
    .name = "CH340",
#endif
    .init = ch340d_init,
    .reset = ch340d_reset,
    .open = ch340d_open,
    .control_xfer_cb = ch340d_control_xfer_cb,
    .xfer_cb = ch340d_xfer_cb,
    .sof = NULL,
};

usbd_class_driver_t const* usbd_app_driver_get_cb(uint8_t* driver_count) {
    *driver_count = 1;
    return &s_ch340_driver;
}

// ---------------------------------------------------------------- vendor requests
#define REQ_READ_VERSION 0x5F
#define REQ_READ_REG 0x95
#define REQ_WRITE_REG 0x9A
#define REQ_SERIAL_INIT 0xA1
#define REQ_MODEM_CTRL 0xA4
#define REG_BREAK 0x05
#define REG_MSR 0x06
#define REG_PRESCALER 0x12
#define REG_DIVISOR 0x13
#define REG_LCR 0x18
#define BIT_DTR 0x20
#define BIT_RTS 0x40

// Linux ch341.c: baud = 48 MHz / (2^(12 - 3*ps - fact) * (256 - divisor)).
// Prescaler bits 0-1 = ps, bit 2 = fact; bit 7 (and bit 3 sent by Windows) ignored.
static uint32_t decode_baud(uint8_t prescaler, uint8_t divisor) {
    const uint32_t ps = prescaler & 0x03, fact = (prescaler >> 2) & 0x01;
    const uint32_t div = 256u - divisor;               // divisor 0 -> 256
    return 48000000u / ((1u << (12 - 3 * ps - fact)) * div);
}

static void reboot_task(void* arg) {
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(100));   // let the host finish the request and close the port
    usb_persist_restart(RESTART_BOOTLOADER);   // ROM loader on USB-Serial/JTAG (303A:1001)
    vTaskDelete(NULL);
}

static void maybe_reboot(bool dtr_was, bool dtr_now) {
#if CH340_REBOOT_ON_1200
    const uint32_t b = s_baud;
    if (dtr_was && !dtr_now && b >= 1176 && b <= 1224 && !s_reboot_pending) {
        s_reboot_pending = true;
        xTaskCreate(reboot_task, "ch340rb", 3072, NULL, 2, NULL);
    }
#else
    (void)dtr_was; (void)dtr_now;
#endif
}

static uint8_t reg_read(uint8_t reg) {
    if (reg == REG_MSR) {
        // High nibble reads back the last 0xA4 byte; low nibble = inputs, active low.
        return (uint8_t)((s_reg[REG_MSR] & 0xF0) | (~CH340_MODEM_INPUTS & 0x0F));
    }
    return s_reg[reg];
}

static void line_changed(void) {
    s_baud = decode_baud(s_reg[REG_PRESCALER], s_reg[REG_DIVISOR]);
}

bool tinyusb_vendor_control_request_cb(uint8_t rhport, uint8_t stage, tusb_control_request_t const* req) {
    static uint8_t buf[CFG_TUD_ENDPOINT0_SIZE];
    if (stage != CONTROL_STAGE_SETUP) return true;

    const uint8_t v_lo = (uint8_t)req->wValue, v_hi = (uint8_t)(req->wValue >> 8);
    const uint8_t i_lo = (uint8_t)req->wIndex, i_hi = (uint8_t)(req->wIndex >> 8);

    if (req->bmRequestType_bit.direction == TUSB_DIR_IN) {
        uint16_t len = 2;   // what the chip returns; hosts ask for 2 (Linux), 7 (Windows) or 8 (BSD)
        switch (req->bRequest) {
        case REQ_READ_VERSION:
            buf[0] = CH340_CHIP_VERSION;
            buf[1] = 0x00;
            break;
        case REQ_READ_REG:
            if (CH340_STALL_REG2C_READ && (v_lo == 0x2C || v_hi == 0x2C)) return false;
            buf[0] = reg_read(v_lo);
            buf[1] = reg_read(v_hi);
            break;
        default:   // not sent by any known CH340 driver: zeros of the requested length
            len = req->wLength < sizeof(buf) ? req->wLength : sizeof(buf);
            memset(buf, 0, len);
            break;
        }
        if (len > req->wLength) len = req->wLength;
        return tud_control_xfer(rhport, req, buf, len);
    }

    switch (req->bRequest) {
    case REQ_WRITE_REG:   // two register writes: (v_lo <- i_lo), (v_hi <- i_hi)
        s_reg[v_lo] = i_lo;
        s_reg[v_hi] = i_hi;
        if (v_lo == REG_PRESCALER || v_lo == REG_DIVISOR || v_hi == REG_PRESCALER || v_hi == REG_DIVISOR) {
            line_changed();
        }
        break;
    case REQ_SERIAL_INIT:
        // (0,0) = plain reset (Linux, at probe). Otherwise wValue = LCR << 8 | 0x9C and
        // wIndex = divisor << 8 | prescaler (Windows, FreeBSD, WCH Linux, TinyUSB host).
        if (v_lo == 0x9C) {
            s_reg[REG_LCR] = v_hi;
            s_reg[REG_PRESCALER] = i_lo;
            s_reg[REG_DIVISOR] = i_hi;
            line_changed();
        }
        break;
    case REQ_MODEM_CTRL: {   // wValue low byte = ~(DTR 0x20 | RTS 0x40)
        const bool dtr_was = (s_mcr & BIT_DTR) != 0;
        s_mcr = (uint8_t)(~v_lo & (BIT_DTR | BIT_RTS));
        s_reg[REG_MSR] = v_lo;
        maybe_reboot(dtr_was, (s_mcr & BIT_DTR) != 0);
        break;
    }
    default:   // unknown OUT request: acknowledge
        break;
    }
    if (req->wLength) {   // no CH340 request has an OUT data stage; accept one anyway
        return tud_control_xfer(rhport, req, buf, req->wLength < sizeof(buf) ? req->wLength : sizeof(buf));
    }
    return tud_control_status(rhport, req);
}

// ---------------------------------------------------------------- public API
bool ch340_begin(uint8_t* rx_buf, uint16_t rx_size, uint8_t* tx_buf, uint16_t tx_size) {
    tu_fifo_config(&s_rx_ff, rx_buf, rx_size, 1, false);
    tu_fifo_config(&s_tx_ff, tx_buf, tx_size, 1, false);
    // Both ends locked, so tu_fifo_clear() is safe from either task.
    tu_fifo_config_mutex(&s_rx_ff, osal_mutex_create(&s_rx_wr_mtx), osal_mutex_create(&s_rx_rd_mtx));
    tu_fifo_config_mutex(&s_tx_ff, osal_mutex_create(&s_tx_wr_mtx), osal_mutex_create(&s_tx_rd_mtx));

    memset(s_reg, 0, sizeof(s_reg));
    s_reg[REG_BREAK] = 0xBF;       // bit 0 set = no break
    s_reg[REG_MSR] = 0xFF;         // DTR/RTS off
    s_reg[0x07] = 0xEE;            // as read from a genuine chip
    s_reg[0x0F] = 0xD2;
    s_reg[0x2C] = 0x0B;
    s_reg[REG_PRESCALER] = 0x82;   // 9600 baud (Linux encoding 0xB282)
    s_reg[REG_DIVISOR] = 0xB2;
    s_reg[REG_LCR] = 0xC3;         // 8N1, RX and TX enabled
    line_changed();

    tinyusb_device_config_t cfg = {
        .vid = CH340_VID,
        .pid = CH340_PID,
        .product_name = CH340_PRODUCT,
        .manufacturer_name = "",
        .serial_number = "",       // not referenced by the device descriptor
        .fw_version = CH340_BCD_DEVICE,
        .usb_version = 0x0110,
        .usb_class = 0xFF,
        .usb_subclass = 0x00,
        .usb_protocol = 0x00,
        .usb_attributes = 0x80,
        .usb_power_ma = 96,
        .webusb_enabled = false,   // vendor requests must all reach the callback above
        .webusb_url = "",
    };
    return tinyusb_init(&cfg) == ESP_OK;
}

bool ch340_ready(void) { return tud_ready() && s_ep.ep_in != 0; }

size_t ch340_available(void) { return tu_fifo_count(&s_rx_ff); }

size_t ch340_read(uint8_t* buf, size_t max) {
    const size_t n = tu_fifo_read_n(&s_rx_ff, buf, (uint16_t)(max > 0xFFFF ? 0xFFFF : max));
    prep_out();   // re-arm OUT if it was parked on a full FIFO
    return n;
}

size_t ch340_write_space(void) { return ch340_ready() ? tu_fifo_remaining(&s_tx_ff) : 0; }

size_t ch340_write(const uint8_t* data, size_t n) {
    if (!ch340_ready()) return 0;
    const size_t w = tu_fifo_write_n(&s_tx_ff, data, (uint16_t)(n > 0xFFFF ? 0xFFFF : n));
    flush_in();
    return w;
}

void ch340_discard_tx(void) { tu_fifo_clear(&s_tx_ff); }

uint32_t ch340_baud(void) { return s_baud; }
uint8_t ch340_lcr(void) { return s_reg[REG_LCR]; }
bool ch340_dtr(void) { return (s_mcr & BIT_DTR) != 0; }
bool ch340_rts(void) { return (s_mcr & BIT_RTS) != 0; }

#endif  // HOST_PORT_CH340 && !ARDUINO_USB_MODE

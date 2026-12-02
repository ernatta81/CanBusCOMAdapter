#include "can_bus.h"

#include <Arduino.h>
#include <driver/twai.h>
#include <esp_heap_caps.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <string.h>

#include "can_timing.h"
#include "config.h"

#if CAN_LISTEN_ONLY_ERRATA_FIX
#include <hal/twai_ll.h>
#include <soc/twai_struct.h>
#endif

namespace canbus {

namespace {

enum class Op : uint8_t { Open, Close };

struct Request {
    Op op;
    CanConfig cfg;
};

// Counters kept by the driver; they restart from zero at every install.
struct DriverCounters {
    uint32_t txFailed = 0;
    uint32_t rxMissed = 0;
    uint32_t rxOverrun = 0;
    uint32_t arbLost = 0;
    uint32_t busErrors = 0;
};

constexpr uint32_t kAlerts = TWAI_ALERT_BUS_OFF | TWAI_ALERT_BUS_RECOVERED | TWAI_ALERT_RECOVERY_IN_PROGRESS |
                             TWAI_ALERT_ERR_PASS | TWAI_ALERT_ERR_ACTIVE | TWAI_ALERT_ABOVE_ERR_WARN |
                             TWAI_ALERT_BELOW_ERR_WARN | TWAI_ALERT_RX_QUEUE_FULL | TWAI_ALERT_RX_FIFO_OVERRUN |
                             TWAI_ALERT_ARB_LOST | TWAI_ALERT_BUS_ERROR | TWAI_ALERT_TX_FAILED;

constexpr uint32_t kStatusPollMs = 20;
constexpr uint32_t kRecoveryWaitMs = 1000;
constexpr int kMaxRxPerLoop = 32;

gpio_num_t s_txPin = GPIO_NUM_NC;
gpio_num_t s_rxPin = GPIO_NUM_NC;

QueueHandle_t s_reqQueue = nullptr;
QueueHandle_t s_txQueue = nullptr;
QueueHandle_t s_rxQueue = nullptr;
SemaphoreHandle_t s_reqDone = nullptr;
SemaphoreHandle_t s_reqMutex = nullptr;
volatile bool s_reqResult = false;

// Shared with other tasks.
portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
CanStatus s_status;              // guarded by s_mux (driver counters filled in status())
uint8_t s_flags = 0;             // guarded by s_mux
DriverCounters s_drvAccum;       // guarded by s_mux: previous installs
DriverCounters s_drvLast;        // guarded by s_mux: current install
DriverCounters s_drvZero;        // guarded by s_mux: subtracted after a counter reset
volatile bool s_open = false;
volatile bool s_sendAllowed = false;
volatile uint32_t s_txTaken = 0;     // frames taken from s_txQueue (sent or dropped)
size_t s_rxQueueLen = 0;
volatile bool s_resetRequested = false;

// Owned by the CAN task.
bool s_installed = false;
CanConfig s_cfg;
bool s_recoveryStarted = false;
uint32_t s_lastPollMs = 0;

void addFlags(uint8_t flags) {
    portENTER_CRITICAL(&s_mux);
    s_flags |= flags;
    portEXIT_CRITICAL(&s_mux);
}

void setState(BusState st) {
    portENTER_CRITICAL(&s_mux);
    s_status.state = st;
    portEXIT_CRITICAL(&s_mux);
}

void pushRx(const CanRxFrame& r) {
    if (xQueueSend(s_rxQueue, &r, 0) == pdTRUE) {
        portENTER_CRITICAL(&s_mux);
        s_status.rxFrames++;
        portEXIT_CRITICAL(&s_mux);
    } else {
        portENTER_CRITICAL(&s_mux);
        s_status.rxDropped++;
        s_flags |= LawicelFlag::RxFifoFull;
        portEXIT_CRITICAL(&s_mux);
    }
}

twai_mode_t driverMode(CanMode m) {
    switch (m) {
        case CanMode::ListenOnly:
        case CanMode::LoopbackSilent:
            return TWAI_MODE_LISTEN_ONLY;
        case CanMode::Loopback:
            return TWAI_MODE_NO_ACK;
        case CanMode::Normal:
        default:
            return TWAI_MODE_NORMAL;
    }
}

bool driverListenOnly() { return driverMode(s_cfg.mode) == TWAI_MODE_LISTEN_ONLY; }

#if CAN_LISTEN_ONLY_ERRATA_FIX
void forceErrorPassive() {
    // REC is frozen in listen-only mode; at 128 the controller is error-passive
    // and only sends recessive (passive) error flags.
    twai_ll_enter_reset_mode(&TWAI);
    twai_ll_set_rec(&TWAI, 128);
    twai_ll_exit_reset_mode(&TWAI);
}
#endif

void startRecovery() {
#if CAN_AUTO_BUS_OFF_RECOVERY
    if (!s_recoveryStarted && twai_initiate_recovery() == ESP_OK) {
        s_recoveryStarted = true;
        setState(BusState::Recovering);
    }
#endif
}

void captureDriverCounters(const twai_status_info_t& info) {
    portENTER_CRITICAL(&s_mux);
    s_drvLast.txFailed = info.tx_failed_count;
    s_drvLast.rxMissed = info.rx_missed_count;
    s_drvLast.rxOverrun = info.rx_overrun_count;
    s_drvLast.arbLost = info.arb_lost_count;
    s_drvLast.busErrors = info.bus_error_count;
    portEXIT_CRITICAL(&s_mux);
}

// Move the counters of the current install into the accumulated totals.
void retireDriverCounters() {
    portENTER_CRITICAL(&s_mux);
    s_drvAccum.txFailed += s_drvLast.txFailed - s_drvZero.txFailed;
    s_drvAccum.rxMissed += s_drvLast.rxMissed - s_drvZero.rxMissed;
    s_drvAccum.rxOverrun += s_drvLast.rxOverrun - s_drvZero.rxOverrun;
    s_drvAccum.arbLost += s_drvLast.arbLost - s_drvZero.arbLost;
    s_drvAccum.busErrors += s_drvLast.busErrors - s_drvZero.busErrors;
    s_drvLast = DriverCounters();
    s_drvZero = DriverCounters();
    portEXIT_CRITICAL(&s_mux);
}

// Uninstall when the driver allows it (stopped or bus-off).
void tryUninstall() {
    if (!s_installed) return;
    twai_status_info_t info;
    if (twai_get_status_info(&info) == ESP_OK) captureDriverCounters(info);
    if (twai_driver_uninstall() == ESP_OK) {
        s_installed = false;
        s_recoveryStarted = false;
        retireDriverCounters();
        setState(BusState::Closed);
    }
}

void doClose() {
    s_open = false;
    s_sendAllowed = false;
    portENTER_CRITICAL(&s_mux);
    s_status.open = false;
    portEXIT_CRITICAL(&s_mux);

    if (s_installed) {
        twai_status_info_t info;
        if (twai_get_status_info(&info) == ESP_OK) {
            if (info.state == TWAI_STATE_RUNNING) {
                twai_stop();
            } else if (info.state == TWAI_STATE_RECOVERING) {
                // Neither stop nor uninstall is accepted while recovering.
                const uint32_t start = millis();
                while (millis() - start < kRecoveryWaitMs) {
                    vTaskDelay(pdMS_TO_TICKS(10));
                    if (twai_get_status_info(&info) == ESP_OK && info.state != TWAI_STATE_RECOVERING) break;
                }
            }
        }
        tryUninstall();
        // If the bus is stuck dominant the recovery never ends; the status poll
        // finishes the uninstall as soon as the driver allows it.
    }
    // Nothing from a closed session may reach the host or the bus later.
    xQueueReset(s_txQueue);
    xQueueReset(s_rxQueue);
}

bool doOpen(const CanConfig& cfg) {
    if (s_installed) doClose();
    if (s_installed) return false;
    if (!cantiming::isValid(cfg.timing)) return false;

    s_cfg = cfg;
    const twai_mode_t mode = driverMode(cfg.mode);
    twai_general_config_t g = TWAI_GENERAL_CONFIG_DEFAULT(s_txPin, s_rxPin, mode);
    g.tx_queue_len = CAN_DRIVER_TX_QUEUE_LEN;
    g.rx_queue_len = CAN_DRIVER_RX_QUEUE_LEN;
    g.alerts_enabled = kAlerts;

    twai_timing_config_t t = {};
    t.brp = cfg.timing.brp;
    t.tseg_1 = cfg.timing.tseg1;
    t.tseg_2 = cfg.timing.tseg2;
    t.sjw = cfg.timing.sjw;
    t.triple_sampling = cfg.timing.tripleSampling;

    twai_filter_config_t f = {};
    f.acceptance_code = cfg.acceptanceCode;
    f.acceptance_mask = cfg.acceptanceMask;
    f.single_filter = cfg.singleFilter;

    if (twai_driver_install(&g, &t, &f) != ESP_OK) return false;
    if (twai_start() != ESP_OK) {
        twai_driver_uninstall();
        return false;
    }
#if CAN_LISTEN_ONLY_ERRATA_FIX
    if (mode == TWAI_MODE_LISTEN_ONLY) forceErrorPassive();
#endif
    uint32_t dummy;
    twai_read_alerts(&dummy, 0);

    s_installed = true;
    s_recoveryStarted = false;
    xQueueReset(s_txQueue);
    xQueueReset(s_rxQueue);

    portENTER_CRITICAL(&s_mux);
    s_status.open = true;
    s_status.mode = cfg.mode;
    s_status.bitrate = cantiming::bitrateOf(cfg.timing);
    s_status.state = BusState::ErrorActive;
    s_status.tec = 0;
    s_status.rec = 0;
    s_flags = 0;
    portEXIT_CRITICAL(&s_mux);

    s_sendAllowed = cfg.mode != CanMode::ListenOnly;
    s_open = true;
    return true;
}

// Returns true if the driver queue was full and frames are still waiting.
bool pumpTx() {
    CanFrame f;
    while (xQueuePeek(s_txQueue, &f, 0) == pdTRUE) {
        if (s_cfg.mode == CanMode::LoopbackSilent) {
            // Bus untouched: the frame comes straight back to the host. Wait
            // while the host side is full instead of dropping the echo (this
            // also keeps the task from spinning under a continuous flood).
            if (uxQueueSpacesAvailable(s_rxQueue) == 0) return true;
            xQueueReceive(s_txQueue, &f, 0);
            s_txTaken = s_txTaken + 1;
            CanRxFrame r;
            r.frame = f;
            r.timestampMs = millis();
            pushRx(r);
            portENTER_CRITICAL(&s_mux);
            s_status.txFrames++;
            portEXIT_CRITICAL(&s_mux);
            continue;
        }

        twai_message_t m = {};
        m.identifier = f.id;
        m.extd = f.ext ? 1 : 0;
        m.rtr = f.rtr ? 1 : 0;
        m.ss = s_cfg.oneShot ? 1 : 0;
        m.self = (s_cfg.mode == CanMode::Loopback) ? 1 : 0;
        m.data_length_code = f.dlc;
        if (!f.rtr) memcpy(m.data, f.data, f.dlc);

        const esp_err_t err = twai_transmit(&m, 0);
        if (err == ESP_ERR_TIMEOUT || err == ESP_FAIL) return true;   // driver queue full, retry later
        xQueueReceive(s_txQueue, &f, 0);
        s_txTaken = s_txTaken + 1;
        portENTER_CRITICAL(&s_mux);
        if (err == ESP_OK) {
            s_status.txFrames++;
        } else {
            s_status.txDropped++;   // bus-off, recovering or invalid frame
        }
        portEXIT_CRITICAL(&s_mux);
    }
    return false;
}

void deliver(const twai_message_t& m) {
    if (s_cfg.mode == CanMode::LoopbackSilent) return;   // receiver disconnected from the bus
    CanRxFrame r;
    r.frame.id = m.identifier;
    r.frame.ext = m.extd != 0;
    r.frame.rtr = m.rtr != 0;
    r.frame.dlc = m.data_length_code > 8 ? 8 : m.data_length_code;
    if (!r.frame.rtr) memcpy(r.frame.data, m.data, r.frame.dlc);
    r.timestampMs = millis();
    pushRx(r);
}

void handleAlerts(uint32_t alerts) {
    uint8_t flags = 0;
    // In listen-only mode the error state is forced (errata fix) and meaningless.
    if (!driverListenOnly()) {
        if (alerts & TWAI_ALERT_ABOVE_ERR_WARN) flags |= LawicelFlag::ErrorWarning;
        if (alerts & TWAI_ALERT_ERR_PASS) flags |= LawicelFlag::ErrorPassive;
    }
    if (alerts & TWAI_ALERT_ARB_LOST) flags |= LawicelFlag::ArbitrationLost;
    if (alerts & TWAI_ALERT_BUS_ERROR) flags |= LawicelFlag::BusError;
    if (alerts & TWAI_ALERT_RX_QUEUE_FULL) flags |= LawicelFlag::RxFifoFull;
    if (alerts & TWAI_ALERT_RX_FIFO_OVERRUN) flags |= LawicelFlag::DataOverrun;
    if (alerts & TWAI_ALERT_BUS_OFF) {
        flags |= LawicelFlag::BusError;
        portENTER_CRITICAL(&s_mux);
        s_status.busOffCount++;
        s_status.state = BusState::BusOff;
        portEXIT_CRITICAL(&s_mux);
        if (s_open) startRecovery();
    }
    if (alerts & TWAI_ALERT_BUS_RECOVERED) {
        s_recoveryStarted = false;
        if (s_open) {
            twai_start();
        } else {
            tryUninstall();
        }
    }
    if (flags) addFlags(flags);
}

void pollStatus() {
    twai_status_info_t info;
    if (twai_get_status_info(&info) != ESP_OK) return;
    captureDriverCounters(info);

    uint32_t tec = info.tx_error_counter;
    uint32_t rec = info.rx_error_counter;
#if CAN_LISTEN_ONLY_ERRATA_FIX
    // REC was forced to 128 by the errata fix and is frozen in listen-only mode.
    if (driverListenOnly()) rec = rec >= 128 ? rec - 128 : 0;
#endif

    BusState st = BusState::ErrorActive;
    switch (info.state) {
        case TWAI_STATE_RUNNING:
            if (tec >= 128 || rec >= 128) {
                st = BusState::ErrorPassive;
            } else if (tec >= 96 || rec >= 96) {
                st = BusState::ErrorWarning;
            }
            break;
        case TWAI_STATE_BUS_OFF:
            st = BusState::BusOff;
            if (s_open) {
                startRecovery();
            } else {
                tryUninstall();
            }
            break;
        case TWAI_STATE_RECOVERING:
            st = BusState::Recovering;
            break;
        case TWAI_STATE_STOPPED:
        default:
            // Only reached after a completed recovery.
            st = BusState::Recovering;
            s_recoveryStarted = false;
            if (s_open) {
                if (twai_start() == ESP_OK) st = BusState::ErrorActive;
            } else {
                tryUninstall();
            }
            break;
    }
    if (!s_installed) return;

    portENTER_CRITICAL(&s_mux);
    s_status.state = st;
    s_status.tec = tec > 255 ? 255 : (uint8_t)tec;
    s_status.rec = rec > 255 ? 255 : (uint8_t)rec;
    portEXIT_CRITICAL(&s_mux);
}

void handleReset() {
    s_resetRequested = false;
    portENTER_CRITICAL(&s_mux);
    s_status.rxFrames = 0;
    s_status.txFrames = 0;
    s_status.txDropped = 0;
    s_status.rxDropped = 0;
    s_status.busOffCount = 0;
    s_drvAccum = DriverCounters();
    s_drvZero = s_drvLast;
    portEXIT_CRITICAL(&s_mux);
}

void canTask(void*) {
    for (;;) {
        Request req;
        const TickType_t reqWait = s_installed ? 0 : pdMS_TO_TICKS(100);
        if (xQueueReceive(s_reqQueue, &req, reqWait) == pdTRUE) {
            bool ok = true;
            if (req.op == Op::Open) {
                ok = doOpen(req.cfg);
            } else {
                doClose();
            }
            s_reqResult = ok;
            xSemaphoreGive(s_reqDone);
        }
        if (s_resetRequested) handleReset();
        if (!s_installed) continue;

        const bool txStalled = pumpTx();

        uint32_t alerts = 0;
        if (twai_read_alerts(&alerts, 0) == ESP_OK && alerts != 0) handleAlerts(alerts);
        if (!s_installed) continue;

        // Block for one tick at most so that host frames and requests are served
        // quickly, but always block when the driver TX queue is full: spinning
        // would starve the IPC task of CAN_CORE, which every flash write on the
        // other core waits for (it runs at the caller's lower priority).
        const TickType_t wait = (uxQueueMessagesWaiting(s_txQueue) > 0 && !txStalled) ? 0 : 1;
        twai_message_t m;
        for (int i = 0; i < kMaxRxPerLoop; i++) {
            if (twai_receive(&m, i == 0 ? wait : 0) != ESP_OK) break;
            deliver(m);
        }

        const uint32_t now = millis();
        if (now - s_lastPollMs >= kStatusPollMs) {
            s_lastPollMs = now;
            pollStatus();
        }
    }
}

bool request(Op op, const CanConfig* cfg) {
    xSemaphoreTake(s_reqMutex, portMAX_DELAY);
    Request req;
    req.op = op;
    if (cfg) req.cfg = *cfg;
    xQueueSend(s_reqQueue, &req, portMAX_DELAY);
    xSemaphoreTake(s_reqDone, portMAX_DELAY);
    const bool ok = s_reqResult;
    xSemaphoreGive(s_reqMutex);
    return ok;
}

}  // namespace

bool begin(int txPin, int rxPin) {
    s_txPin = (gpio_num_t)txPin;
    s_rxPin = (gpio_num_t)rxPin;
    s_reqQueue = xQueueCreate(1, sizeof(Request));
    s_txQueue = xQueueCreate(CAN_TX_QUEUE_LEN, sizeof(CanFrame));
    // The large CAN -> host queue goes to PSRAM. Only tasks touch it (never an
    // ISR), and tasks are stalled while the flash cache is off, so PSRAM is safe.
    static StaticQueue_t rxQueueStruct;
    void* rxStorage = heap_caps_malloc((size_t)CAN_RX_QUEUE_LEN_PSRAM * sizeof(CanRxFrame), MALLOC_CAP_SPIRAM);
    if (rxStorage) {
        s_rxQueueLen = CAN_RX_QUEUE_LEN_PSRAM;
        s_rxQueue = xQueueCreateStatic(CAN_RX_QUEUE_LEN_PSRAM, sizeof(CanRxFrame), (uint8_t*)rxStorage, &rxQueueStruct);
    } else {
        s_rxQueueLen = CAN_RX_QUEUE_LEN;
        s_rxQueue = xQueueCreate(CAN_RX_QUEUE_LEN, sizeof(CanRxFrame));
    }
    s_reqDone = xSemaphoreCreateBinary();
    s_reqMutex = xSemaphoreCreateMutex();
    if (!s_reqQueue || !s_txQueue || !s_rxQueue || !s_reqDone || !s_reqMutex) return false;
    // CAN_CORE, which runs nothing else (config.h, cpu_cores.cpp). The driver is
    // installed by this task, and the TWAI interrupt is allocated on the core of
    // the installing task: interrupt and task share the reserved core.
    return xTaskCreatePinnedToCore(canTask, CAN_TASK_NAME, 4096, nullptr, 10, nullptr, CAN_CORE) == pdPASS;
}

bool open(const CanConfig& cfg) { return request(Op::Open, &cfg); }

void close() { request(Op::Close, nullptr); }

bool isOpen() { return s_open; }

bool send(const CanFrame& frame) {
    if (!s_open || !s_sendAllowed || frame.dlc > 8) return false;
    if (xQueueSend(s_txQueue, &frame, 0) == pdTRUE) return true;
    // Counted by the caller (adapter: framesRejected), not as txDropped.
    addFlags(LawicelFlag::TxFifoFull);
    return false;
}

size_t txSpace() { return uxQueueSpacesAvailable(s_txQueue); }

uint32_t txProgress() { return s_txTaken; }

size_t rxQueued() { return s_rxQueue ? uxQueueMessagesWaiting(s_rxQueue) : 0; }

size_t rxCapacity() { return s_rxQueueLen; }

bool peekRx(CanRxFrame& out, TickType_t wait) { return xQueuePeek(s_rxQueue, &out, wait) == pdTRUE; }

void popRx() {
    CanRxFrame dummy;
    xQueueReceive(s_rxQueue, &dummy, 0);
}

CanStatus status() {
    portENTER_CRITICAL(&s_mux);
    CanStatus st = s_status;
    st.txFailed = s_drvAccum.txFailed + s_drvLast.txFailed - s_drvZero.txFailed;
    st.rxMissed = s_drvAccum.rxMissed + s_drvLast.rxMissed - s_drvZero.rxMissed;
    st.rxOverrun = s_drvAccum.rxOverrun + s_drvLast.rxOverrun - s_drvZero.rxOverrun;
    st.arbLost = s_drvAccum.arbLost + s_drvLast.arbLost - s_drvZero.arbLost;
    st.busErrors = s_drvAccum.busErrors + s_drvLast.busErrors - s_drvZero.busErrors;
    portEXIT_CRITICAL(&s_mux);
    return st;
}

uint8_t takeLawicelFlags() {
    portENTER_CRITICAL(&s_mux);
    const uint8_t f = s_flags;
    s_flags = 0;
    portEXIT_CRITICAL(&s_mux);
    return f;
}

void resetCounters() { s_resetRequested = true; }

}  // namespace canbus

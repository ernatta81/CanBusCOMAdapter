#include "cpu_cores.h"

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <soc/interrupt_core0_reg.h>
#include <soc/interrupt_core1_reg.h>
#include <soc/periph_defs.h>
#include <soc/soc.h>
#include <stdio.h>
#include <string.h>

#define CPUCORES_STR2(x) #x
#define CPUCORES_STR(x) CPUCORES_STR2(x)

static_assert(CAN_CORE + SYSTEM_CORE == 1, "CAN_CORE and SYSTEM_CORE must be the two cores");

namespace {

// ESP-IDF's inter-processor-call task of CAN_CORE ("ipc%d", esp_ipc.c): flash
// writes stop the other core through it, so it has to stay there.
constexpr char kIpcTaskName[] = "ipc" CPUCORES_STR(CAN_CORE);

// The idle tasks are created inside the kernel's tasks.c and never reach the
// wrapper; matched anyway, since moving one would break the scheduler.
bool allowedOnCanCore(const char* name) {
    return name && (strcmp(name, CAN_TASK_NAME) == 0 || strcmp(name, kIpcTaskName) == 0 ||
                    strncmp(name, "IDLE", 4) == 0);
}

int8_t coreOf(BaseType_t core) { return (core == 0 || core == 1) ? (int8_t)core : -1; }

// --- Creation log -----------------------------------------------------------
// Filled by the wrapper from the first task the system creates, before any
// constructor has run: plain zero-initialised data and a statically
// initialised spinlock only.

struct Created {
    char name[configMAX_TASK_NAME_LEN];
    int8_t core;
    uint8_t priority;
};

constexpr size_t kMaxCreated = cpucores::kMaxTasks;
Created s_created[kMaxCreated];
size_t s_createdCount = 0;
portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;

// Tasks that come and go (the WiFi tasks on every portal start) keep one entry.
void record(const char* name, BaseType_t core, UBaseType_t priority) {
    char n[configMAX_TASK_NAME_LEN] = {};
    if (name) strncpy(n, name, sizeof(n) - 1);
    portENTER_CRITICAL(&s_lock);
    size_t i = 0;
    while (i < s_createdCount && strcmp(s_created[i].name, n) != 0) i++;
    if (i == s_createdCount && s_createdCount < kMaxCreated) s_createdCount++;
    if (i < s_createdCount) {
        memcpy(s_created[i].name, n, sizeof(n));
        s_created[i].core = coreOf(core);
        s_created[i].priority = priority > 255 ? 255 : (uint8_t)priority;
    }
    portEXIT_CRITICAL(&s_lock);
}

BaseType_t place(const char* name, BaseType_t requested) {
    return allowedOnCanCore(name) ? requested : SYSTEM_CORE;
}

// --- Interrupt matrix -------------------------------------------------------
// One map register per interrupt source and core holds the CPU interrupt the
// source is routed to.

static_assert(INTERRUPT_CORE0_CAN_INT_MAP_REG == INTERRUPT_CORE0_MAC_INTR_MAP_REG + 4 * ETS_TWAI_INTR_SOURCE,
              "interrupt matrix layout (core 0)");
static_assert(INTERRUPT_CORE1_CAN_INT_MAP_REG == INTERRUPT_CORE1_MAC_INTR_MAP_REG + 4 * ETS_TWAI_INTR_SOURCE,
              "interrupt matrix layout (core 1)");

uint32_t mapOf(int core, int source) {
    const uint32_t base = core == 0 ? INTERRUPT_CORE0_MAC_INTR_MAP_REG : INTERRUPT_CORE1_MAC_INTR_MAP_REG;
    return REG_READ(base + 4 * (uint32_t)source) & 0x1F;
}

// A source that is not in use sits on a CPU-internal interrupt no peripheral can
// raise: 16 after reset, ETS_INVALID_INUM (6) once ESP-IDF cleared or freed it.
bool routed(uint32_t cpuInterrupt) {
    switch (cpuInterrupt) {
        case ETS_INVALID_INUM:   // 6, timer 0
        case 7:                  // software 0
        case 11:                 // profiling
        case 15:                 // timer 1
        case 16:                 // timer 2
        case 29:                 // software 1
            return false;
        default:
            return true;
    }
}

// Interrupts every core has by design: FreeRTOS tick, cross-core yield and IPC,
// watchdogs, cache and memory-protection error reports.
bool systemSource(int source) {
    switch (source) {
        case ETS_TG0_WDT_LEVEL_INTR_SOURCE:
        case ETS_TG1_WDT_LEVEL_INTR_SOURCE:
        case ETS_CACHE_IA_INTR_SOURCE:
        case ETS_SYSTIMER_TARGET0_EDGE_INTR_SOURCE:
        case ETS_SYSTIMER_TARGET1_EDGE_INTR_SOURCE:
        case ETS_SYSTIMER_TARGET2_EDGE_INTR_SOURCE:
        case ETS_SPI_MEM_REJECT_CACHE_INTR_SOURCE:
        case ETS_DCACHE_PRELOAD0_INTR_SOURCE:
        case ETS_ICACHE_PRELOAD0_INTR_SOURCE:
        case ETS_DCACHE_SYNC0_INTR_SOURCE:
        case ETS_ICACHE_SYNC0_INTR_SOURCE:
            return true;
        default:
            // FROM_CPU_INTR0..3, assist debug, PMS violations, cache access
            // errors, peripheral backup, external memory reject.
            return source >= ETS_FROM_CPU_INTR0_SOURCE && source != ETS_USB_SERIAL_JTAG_INTR_SOURCE;
    }
}

const char* sourceName(int source) {
    switch (source) {
        case ETS_WIFI_MAC_INTR_SOURCE:
        case ETS_WIFI_MAC_NMI_SOURCE:
        case ETS_WIFI_PWR_INTR_SOURCE:
        case ETS_WIFI_BB_INTR_SOURCE:
            return "WiFi";
        case ETS_GPIO_INTR_SOURCE:
        case ETS_GPIO_INTR_SOURCE2:
            return "GPIO";
        case ETS_USB_INTR_SOURCE:
            return "USB";
        case ETS_USB_SERIAL_JTAG_INTR_SOURCE:
            return "USB-JTAG";
        case ETS_I2C_EXT0_INTR_SOURCE:
        case ETS_I2C_EXT1_INTR_SOURCE:
            return "I2C";
        case ETS_SPI2_INTR_SOURCE:
        case ETS_SPI3_INTR_SOURCE:
        case ETS_SPI2_DMA_INTR_SOURCE:
        case ETS_SPI3_DMA_INTR_SOURCE:
            return "SPI";
        case ETS_UART0_INTR_SOURCE:
        case ETS_UART1_INTR_SOURCE:
        case ETS_UART2_INTR_SOURCE:
            return "UART";
        default:
            return nullptr;
    }
}

void append(char* buf, size_t size, const char* item) {
    const size_t len = strlen(buf);
    if (len + 1 >= size) return;
    snprintf(buf + len, size - len, "%s%s", len ? ", " : "", item);
}

}  // namespace

// --- Linker wrappers (-Wl,--wrap=...) -----------------------------------------
// xTaskCreate() and xTaskCreateStatic() are inline functions that call these
// with tskNO_AFFINITY, so every task creation outside the kernel's own
// tasks.c (the idle tasks) ends up here.

extern "C" {

BaseType_t __real_xTaskCreatePinnedToCore(TaskFunction_t code, const char* const name, const uint32_t stackDepth,
                                          void* const params, UBaseType_t priority, TaskHandle_t* const created,
                                          const BaseType_t core);
TaskHandle_t __real_xTaskCreateStaticPinnedToCore(TaskFunction_t code, const char* const name,
                                                  const uint32_t stackDepth, void* const params,
                                                  UBaseType_t priority, StackType_t* const stack,
                                                  StaticTask_t* const tcb, const BaseType_t core);

BaseType_t __wrap_xTaskCreatePinnedToCore(TaskFunction_t code, const char* const name, const uint32_t stackDepth,
                                          void* const params, UBaseType_t priority, TaskHandle_t* const created,
                                          const BaseType_t core) {
    const BaseType_t target = place(name, core);
    record(name, target, priority);
    return __real_xTaskCreatePinnedToCore(code, name, stackDepth, params, priority, created, target);
}

TaskHandle_t __wrap_xTaskCreateStaticPinnedToCore(TaskFunction_t code, const char* const name,
                                                  const uint32_t stackDepth, void* const params,
                                                  UBaseType_t priority, StackType_t* const stack,
                                                  StaticTask_t* const tcb, const BaseType_t core) {
    const BaseType_t target = place(name, core);
    record(name, target, priority);
    return __real_xTaskCreateStaticPinnedToCore(code, name, stackDepth, params, priority, stack, tcb, target);
}

}  // extern "C"

namespace cpucores {

void snapshot(Snapshot& out) {
    Created log[kMaxCreated];
    portENTER_CRITICAL(&s_lock);
    const size_t logged = s_createdCount;
    memcpy(log, s_created, logged * sizeof(Created));
    portEXIT_CRITICAL(&s_lock);

    out.taskCount = 0;
    out.canTaskOnCore = false;
    out.canIrqCore = -1;
    out.foreign[0] = '\0';

    auto add = [&](const char* name, int8_t core, uint8_t priority) {
        if (core == CAN_CORE && strcmp(name, CAN_TASK_NAME) == 0) out.canTaskOnCore = true;
        if (out.taskCount == kMaxTasks) return;
        TaskInfo& t = out.tasks[out.taskCount++];
        strncpy(t.name, name, sizeof(t.name) - 1);
        t.name[sizeof(t.name) - 1] = '\0';
        t.core = core;
        t.priority = priority;
    };

    for (size_t i = 0; i < logged; i++) {
        if (log[i].name[0] == '\0') continue;
        // Only tasks that still exist; their affinity is read back from the kernel.
        const TaskHandle_t h = xTaskGetHandle(log[i].name);
        if (!h) continue;
        const int8_t core = coreOf(xTaskGetAffinity(h));
        add(log[i].name, core, log[i].priority);
        if ((core == CAN_CORE || core < 0) && !allowedOnCanCore(log[i].name)) append(out.foreign, sizeof(out.foreign), log[i].name);
    }
    for (int c = 0; c < portNUM_PROCESSORS; c++) {
        const TaskHandle_t h = xTaskGetIdleTaskHandleForCPU(c);
        if (h) add(pcTaskGetName(h), (int8_t)c, tskIDLE_PRIORITY);
    }

    if (routed(mapOf(CAN_CORE, ETS_TWAI_INTR_SOURCE))) {
        out.canIrqCore = CAN_CORE;
    } else if (routed(mapOf(SYSTEM_CORE, ETS_TWAI_INTR_SOURCE))) {
        out.canIrqCore = SYSTEM_CORE;
    }
    for (int s = 0; s < ETS_MAX_INTR_SOURCE; s++) {
        if (s == ETS_TWAI_INTR_SOURCE || systemSource(s) || !routed(mapOf(CAN_CORE, s))) continue;
        char item[24];
        const char* name = sourceName(s);
        if (name) {
            snprintf(item, sizeof(item), "irq %d %s", s, name);
        } else {
            snprintf(item, sizeof(item), "irq %d", s);
        }
        append(out.foreign, sizeof(out.foreign), item);
    }
}

}  // namespace cpucores

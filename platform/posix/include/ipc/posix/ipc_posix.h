/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 Embedded SDV Lab */

/**
 * \file
 * POSIX (pthread) platform for the ipc layer, used for host simulation and tests.
 *
 * - ipc_posix_event_t: latched binary event, stands in for an RTOS event flag or
 *   task notification. Provides the ipc_task_t wake handle of a task.
 * - ipc_posix_irq_line_t: simulated inter-core interrupt line of one core. A
 *   dedicated thread plays the role of the interrupt controller: raise() latches
 *   a pending flag like an SGI pending bit and the thread runs the handler (the
 *   "ISR") asynchronously. Several raises before service collapse into one.
 * - ipc_posix_irq_controller_t: routes ipc_interrupt_t triggers to the line of
 *   the target core.
 */
#ifndef IPC_POSIX_H
#define IPC_POSIX_H

#include "ipc/ipc_types.h"

#include <pthread.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* ------------------------------ event ----------------------------------- */

typedef struct
{
    pthread_mutex_t mutex;
    pthread_cond_t cond;
    bool signalled;
    uint32_t signals;
} ipc_posix_event_t;

int ipc_posix_event_init(ipc_posix_event_t* event);
void ipc_posix_event_destroy(ipc_posix_event_t* event);

/** Sets the event and wakes a waiter. Usable as ipc_wakeup_fn (ctx = event). */
void ipc_posix_event_signal(void* event);

/** Waits until the event is set, then clears it. */
void ipc_posix_event_wait(ipc_posix_event_t* event);

/**
 * Waits at most \p timeout_us microseconds.
 * \return true if the event was set (and is now cleared), false on timeout.
 */
bool ipc_posix_event_wait_us(ipc_posix_event_t* event, uint32_t timeout_us);

/** Returns a wake handle that signals \p event. */
ipc_task_t ipc_posix_event_task(ipc_posix_event_t* event);

/* --------------------------- interrupt line ------------------------------ */

typedef void (*ipc_posix_isr_fn)(void* ctx);

typedef struct
{
    pthread_t thread;
    pthread_mutex_t mutex;
    pthread_cond_t cond;
    bool pending;
    bool running;
    bool started;
    ipc_posix_isr_fn isr;
    void* isr_ctx;
    uint32_t raised;   /**< raise() calls */
    uint32_t serviced; /**< ISR executions */
} ipc_posix_irq_line_t;

/** Starts the interrupt thread that runs \p isr when the line is raised. */
int ipc_posix_irq_line_start(ipc_posix_irq_line_t* line, ipc_posix_isr_fn isr, void* isr_ctx);

/** Stops the interrupt thread. Pending requests are dropped. */
void ipc_posix_irq_line_stop(ipc_posix_irq_line_t* line);

/** Sets the pending flag of the line, like writing an SGI register. */
void ipc_posix_irq_line_raise(ipc_posix_irq_line_t* line);

/* ------------------------- interrupt controller -------------------------- */

#define IPC_POSIX_MAX_CORES 8U

typedef struct
{
    ipc_posix_irq_line_t* lines[IPC_POSIX_MAX_CORES];
} ipc_posix_irq_controller_t;

void ipc_posix_irq_controller_init(ipc_posix_irq_controller_t* controller);

/** Connects the interrupt line of \p core. */
void ipc_posix_irq_controller_attach(
    ipc_posix_irq_controller_t* controller, ipc_core_id_t core, ipc_posix_irq_line_t* line);

/** ipc_trigger_fn implementation; ctx is the controller. */
void ipc_posix_irq_controller_trigger(void* controller, ipc_core_id_t target_core);

/** Returns the inter-core interrupt driver backed by \p controller. */
ipc_interrupt_t ipc_posix_irq_controller_interrupt(ipc_posix_irq_controller_t* controller);

/* ------------------------------- helpers -------------------------------- */

/** Monotonic time in nanoseconds. */
uint64_t ipc_posix_now_ns(void);

/** Sleeps for \p us microseconds. */
void ipc_posix_sleep_us(uint32_t us);

#ifdef __cplusplus
}
#endif

#endif /* IPC_POSIX_H */

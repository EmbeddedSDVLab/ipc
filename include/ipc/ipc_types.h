/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 Embedded SDV Lab */

/**
 * \file
 * Basic types of the cross-core notification layer.
 */
#ifndef IPC_TYPES_H
#define IPC_TYPES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/** Identifies a CPU core. */
typedef uint8_t ipc_core_id_t;

/**
 * Identifies a notification channel on one receiving core. A channel usually
 * stands for one data source, for example one queue or one group of
 * latest-value buffers.
 */
typedef uint8_t ipc_channel_id_t;

/** One bit per channel. */
typedef uint32_t ipc_channel_mask_t;

/** Number of channels one receiving core supports. */
#define IPC_MAX_CHANNELS 32U

/** How the receiving core learns that new data is available. */
typedef enum
{
    /**
     * The notifier task of the receiving core runs cyclically and checks the
     * doorbell and the optional pending sources. No inter-core interrupt is used.
     */
    IPC_MODE_POLLING   = 0,
    /**
     * The sender raises a software generated inter-core interrupt when the
     * doorbell of the receiving core changes from idle to busy. The ISR wakes the
     * notifier task.
     */
    IPC_MODE_INTERRUPT = 1
} ipc_mode_t;

/** Result of configuration and notification calls. */
typedef enum
{
    IPC_OK = 0,
    /** A required pointer argument is NULL. */
    IPC_E_NULL,
    /** Channel id is not below IPC_MAX_CHANNELS, or the mask is empty. */
    IPC_E_INVALID_CHANNEL,
    /** Sender and receiver are on the same core. This layer is cross-core only. */
    IPC_E_SAME_CORE,
    /** Interrupt mode was selected without an inter-core interrupt driver. */
    IPC_E_MISSING_INTERRUPT,
    /** A receiver binding is invalid (no task, duplicate channel, too many...). */
    IPC_E_INVALID_BINDING,
    /** Invalid mode value. */
    IPC_E_INVALID_MODE
} ipc_status_t;

/** Returns the mask bit of \p channel, or 0 if the channel is out of range. */
static inline ipc_channel_mask_t ipc_channel_bit(ipc_channel_id_t const channel)
{ return (channel < IPC_MAX_CHANNELS) ? ((ipc_channel_mask_t)1U << channel) : 0U; }

/* ------------------------------------------------------------------------ */
/* Platform hooks                                                           */
/* ------------------------------------------------------------------------ */

/**
 * Raises a software generated interrupt on core \p target_core.
 *
 * Implemented by the platform with the inter-core interrupt of the device
 * (GIC SGI on Cortex-A/R, general purpose service request on AURIX, messaging
 * unit or hardware semaphore interrupt on other multicore MCUs...). Must not
 * block and may be called while the interrupt is already pending.
 */
typedef void (*ipc_trigger_fn)(void* ctx, ipc_core_id_t target_core);

/** Inter-core interrupt driver of the sending core. */
typedef struct
{
    ipc_trigger_fn trigger;
    void* ctx;
} ipc_interrupt_t;

/**
 * Wakes one task of the local core. The request must be latched (event flag,
 * binary semaphore, task notification...): a wakeup issued while the task is
 * running must make its next wait return immediately.
 *
 * The notifier task wakeup is called from the inter-core ISR in interrupt
 * mode, so it must be ISR safe (for example vTaskNotifyGiveFromISR on FreeRTOS,
 * tx_event_flags_set on ThreadX).
 */
typedef void (*ipc_wakeup_fn)(void* ctx);

/**
 * Wake handle of one task. Two bindings refer to the same task when they point
 * to the same ipc_task_t object.
 */
typedef struct
{
    ipc_wakeup_fn wakeup;
    void* ctx;
} ipc_task_t;

/**
 * Reports whether a shared-memory data source has unread data, without
 * consuming it. Called from the notifier task; must be cheap.
 */
typedef bool (*ipc_pending_fn)(void const* ctx);

/** Optional data source that the notifier checks on every run. */
typedef struct
{
    ipc_pending_fn has_pending;
    void const* ctx;
} ipc_pending_source_t;

#ifdef __cplusplus
}
#endif

#endif /* IPC_TYPES_H */

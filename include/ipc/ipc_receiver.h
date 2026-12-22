/* SPDX-License-Identifier: Apache-2.0 */

/**
 * \file
 * Receiving side of the cross-core notification layer: notifier task logic.
 *
 * The notifier task only detects new data and wakes the consumer tasks. It never
 * consumes data itself, so data stays owned by the consumer task (the OpenBSW
 * middleware for example requires a cluster to be processed in the task that
 * initialized its proxies and skeletons).
 *
 * Polling mode, notifier task:
 * \code
 * for (;;) { ipc_receiver_run(&rx); sleep_until_next_cycle(); }
 * \endcode
 *
 * Interrupt mode:
 * \code
 * void inter_core_isr(void) { ipc_receiver_on_interrupt(&rx); } // wakes the notifier
 * for (;;) { wait_notifier_event(); ipc_receiver_run(&rx); }    // notifier task
 * \endcode
 *
 * Consumer task, both modes:
 * \code
 * for (;;) { wait_my_event(); while (read_one(&item)) { handle(&item); } }
 * \endcode
 */
#ifndef IPC_RECEIVER_H
#define IPC_RECEIVER_H

#include "ipc/ipc_doorbell.h"
#include "ipc/ipc_types.h"

#ifdef __cplusplus
extern "C"
{
#endif

/** Maps one channel of the receiving core to the task that consumes it. */
typedef struct
{
    /** Channel id, below IPC_MAX_CHANNELS and unique per receiver. */
    ipc_channel_id_t channel;
    /** Task to wake. Several channels may share one task (same pointer). */
    ipc_task_t const* task;
    /** Optional source checked on every run in addition to the doorbell, or NULL. */
    ipc_pending_source_t const* source;
} ipc_channel_binding_t;

/** Receiver state. Lives on the receiving core; treat the fields as private. */
typedef struct
{
    ipc_core_id_t local_core;
    ipc_mode_t mode;
    ipc_status_t status;
    ipc_doorbell_t* doorbell;
    ipc_task_t const* notifier_task;
    ipc_channel_binding_t const* bindings;
    size_t binding_count;
    uint32_t interrupts;
    uint32_t unexpected_interrupts;
    uint32_t runs;
    uint32_t empty_runs;
    uint32_t wakeups;
} ipc_receiver_t;

typedef struct
{
    uint32_t interrupts;            /**< on_interrupt calls in interrupt mode */
    uint32_t unexpected_interrupts; /**< on_interrupt calls in polling mode */
    uint32_t runs;                  /**< run calls */
    uint32_t empty_runs;            /**< run calls that found nothing pending */
    uint32_t wakeups;               /**< consumer task wakeups issued */
} ipc_receiver_stats_t;

/**
 * Initializes \p receiver. The result is also stored in the receiver; an invalid
 * receiver does nothing in ipc_receiver_run().
 *
 * \param local_core     core the receiver runs on
 * \param local_doorbell doorbell of this core in shared memory
 * \param mode           must match the mode of the senders
 * \param notifier_task  wake handle of the notifier task, used in interrupt mode
 * \param bindings       channel to task table; must outlive the receiver
 * \param binding_count  number of entries, at most IPC_MAX_CHANNELS
 */
ipc_status_t ipc_receiver_init(
    ipc_receiver_t* receiver,
    ipc_core_id_t local_core,
    ipc_doorbell_t* local_doorbell,
    ipc_mode_t mode,
    ipc_task_t const* notifier_task,
    ipc_channel_binding_t const* bindings,
    size_t binding_count);

/**
 * Entry point of the inter-core ISR. Wakes the notifier task in interrupt mode;
 * only counted in polling mode.
 */
void ipc_receiver_on_interrupt(ipc_receiver_t* receiver);

/**
 * Body of the notifier task: collects pending channels from the doorbell and the
 * pending sources, then wakes each affected task once.
 *
 * \return the channels found pending (0 if none or if the receiver is invalid)
 */
ipc_channel_mask_t ipc_receiver_run(ipc_receiver_t* receiver);

void ipc_receiver_get_stats(ipc_receiver_t const* receiver, ipc_receiver_stats_t* stats);

#ifdef __cplusplus
}
#endif

#endif /* IPC_RECEIVER_H */

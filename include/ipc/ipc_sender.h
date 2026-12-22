/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 Embedded SDV Lab */

/**
 * \file
 * Sending side of the cross-core notification layer.
 *
 * Usage on the sending core:
 *  1. Publish the payload in shared memory (queue push, data unit store...).
 *  2. Call ipc_sender_notify() with the channel of that data.
 *
 * Polling mode: notify only sets the doorbell bit; the remote notifier task finds
 * it on its next cycle. Interrupt mode: notify also raises the inter-core
 * interrupt when the remote doorbell was idle.
 *
 * Cross-core only: a sender whose local and target cores are equal is rejected.
 */
#ifndef IPC_SENDER_H
#define IPC_SENDER_H

#include "ipc/ipc_doorbell.h"
#include "ipc/ipc_types.h"

#ifdef __cplusplus
extern "C"
{
#endif

/** Sender state. Lives on the sending core; treat the fields as private. */
typedef struct
{
    ipc_core_id_t local_core;
    ipc_core_id_t target_core;
    ipc_mode_t mode;
    ipc_status_t status;
    ipc_doorbell_t* doorbell;
    ipc_interrupt_t const* interrupt;
    uint32_t notifications;
    uint32_t interrupts;
    uint32_t rejected;
} ipc_sender_t;

typedef struct
{
    uint32_t notifications; /**< accepted notifications */
    uint32_t interrupts;    /**< inter-core interrupts raised */
    uint32_t rejected;      /**< rejected notifications */
} ipc_sender_stats_t;

/**
 * Initializes \p sender. The result is also stored in the sender, and an
 * invalid sender rejects every notification with that error.
 *
 * \param local_core      core the sender runs on
 * \param target_core     core that owns \p target_doorbell, must differ from local_core
 * \param target_doorbell doorbell of the target core in shared memory
 * \param mode            must match the mode of the target receiver
 * \param interrupt       inter-core interrupt driver; required in IPC_MODE_INTERRUPT
 */
ipc_status_t ipc_sender_init(
    ipc_sender_t* sender,
    ipc_core_id_t local_core,
    ipc_core_id_t target_core,
    ipc_doorbell_t* target_doorbell,
    ipc_mode_t mode,
    ipc_interrupt_t const* interrupt);

/** Signals new data on \p channel to the target core. */
ipc_status_t ipc_sender_notify(ipc_sender_t* sender, ipc_channel_id_t channel);

/** Signals new data on every channel of \p channels to the target core. */
ipc_status_t ipc_sender_notify_mask(ipc_sender_t* sender, ipc_channel_mask_t channels);

void ipc_sender_get_stats(ipc_sender_t const* sender, ipc_sender_stats_t* stats);

#ifdef __cplusplus
}
#endif

#endif /* IPC_SENDER_H */

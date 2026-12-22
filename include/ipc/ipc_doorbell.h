/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 Embedded SDV Lab */

/**
 * \file
 * Doorbell word placed in shared memory, one per receiving core.
 *
 * Multi-producer, single-consumer pending-channel bitmask. Senders on other
 * cores set channel bits with ipc_doorbell_ring(); the notifier task of the
 * receiving core collects them with ipc_doorbell_take().
 *
 * ipc_doorbell_ring() reports whether the doorbell was idle (all bits zero)
 * before the call. Only that transition needs an inter-core interrupt: while
 * the doorbell is busy the receiver has not consumed it yet and will see the
 * new bits with its next take. This coalesces interrupts without losing
 * notifications.
 *
 * Place every ipc_doorbell_t in memory that all participating cores access
 * coherently (shared, non-cached or coherent RAM). The owner core initializes
 * it (IPC_DOORBELL_INIT or ipc_doorbell_reset()) before other cores use it.
 */
#ifndef IPC_DOORBELL_H
#define IPC_DOORBELL_H

#include "ipc/ipc_types.h"

#ifdef __cplusplus
extern "C"
{
#endif

/** Fields are only accessed through the functions below (atomically). */
typedef struct
{
    uint32_t pending;    /**< pending channel bits */
    uint32_t rings;      /**< accepted ring calls */
    uint32_t idle_rings; /**< ring calls that found the doorbell idle */
    uint32_t takes;      /**< take calls that returned at least one bit */
} ipc_doorbell_t;

typedef struct
{
    uint32_t rings;
    uint32_t idle_rings;
    uint32_t takes;
} ipc_doorbell_stats_t;

/** Static initializer. */
#define IPC_DOORBELL_INIT {0U, 0U, 0U, 0U}

/** Clears bits and statistics. Only the owner core calls it, before use. */
void ipc_doorbell_reset(ipc_doorbell_t* doorbell);

/**
 * Marks \p bits as pending. Called by senders after the payload is published.
 *
 * \return true if the doorbell was idle before, i.e. the receiving core must be
 *         signalled; false if \p bits is empty or a signal is already due.
 */
bool ipc_doorbell_ring(ipc_doorbell_t* doorbell, ipc_channel_mask_t bits);

/** Returns all pending bits and clears them. Only the receiving core calls it. */
ipc_channel_mask_t ipc_doorbell_take(ipc_doorbell_t* doorbell);

/** Returns the pending bits without clearing them. */
ipc_channel_mask_t ipc_doorbell_peek(ipc_doorbell_t const* doorbell);

void ipc_doorbell_get_stats(ipc_doorbell_t const* doorbell, ipc_doorbell_stats_t* stats);

#ifdef __cplusplus
}
#endif

#endif /* IPC_DOORBELL_H */

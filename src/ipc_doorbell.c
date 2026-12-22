/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 Embedded SDV Lab */

#include "ipc/ipc_doorbell.h"

#include "ipc/ipc_atomic.h"

void ipc_doorbell_reset(ipc_doorbell_t* const doorbell)
{
    if (doorbell != NULL)
    {
        ipc_atomic_store_relaxed(&doorbell->rings, 0U);
        ipc_atomic_store_relaxed(&doorbell->idle_rings, 0U);
        ipc_atomic_store_relaxed(&doorbell->takes, 0U);
        ipc_atomic_store_release(&doorbell->pending, 0U);
    }
}

bool ipc_doorbell_ring(ipc_doorbell_t* const doorbell, ipc_channel_mask_t const bits)
{
    uint32_t previous;
    bool was_idle;

    if ((doorbell == NULL) || (bits == 0U))
    {
        return false;
    }
    /* acq_rel: payload writes of the sender happen-before the receiver's take. */
    previous = ipc_atomic_fetch_or_acq_rel(&doorbell->pending, bits);
    ipc_atomic_inc_relaxed(&doorbell->rings);
    was_idle = (previous == 0U);
    if (was_idle)
    {
        ipc_atomic_inc_relaxed(&doorbell->idle_rings);
    }
    return was_idle;
}

ipc_channel_mask_t ipc_doorbell_take(ipc_doorbell_t* const doorbell)
{
    ipc_channel_mask_t bits;

    if (doorbell == NULL)
    {
        return 0U;
    }
    bits = ipc_atomic_exchange_acq_rel(&doorbell->pending, 0U);
    if (bits != 0U)
    {
        ipc_atomic_inc_relaxed(&doorbell->takes);
    }
    return bits;
}

ipc_channel_mask_t ipc_doorbell_peek(ipc_doorbell_t const* const doorbell)
{ return (doorbell != NULL) ? ipc_atomic_load_acquire(&doorbell->pending) : 0U; }

void ipc_doorbell_get_stats(ipc_doorbell_t const* const doorbell, ipc_doorbell_stats_t* const stats)
{
    if ((doorbell != NULL) && (stats != NULL))
    {
        stats->rings      = ipc_atomic_load_relaxed(&doorbell->rings);
        stats->idle_rings = ipc_atomic_load_relaxed(&doorbell->idle_rings);
        stats->takes      = ipc_atomic_load_relaxed(&doorbell->takes);
    }
}

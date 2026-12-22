/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 Embedded SDV Lab */

#include "ipc/ipc_sender.h"

#include "ipc/ipc_atomic.h"

static ipc_status_t ipc_sender_reject(ipc_sender_t* const sender, ipc_status_t const status)
{
    ipc_atomic_inc_relaxed(&sender->rejected);
    return status;
}

ipc_status_t ipc_sender_init(
    ipc_sender_t* const sender,
    ipc_core_id_t const local_core,
    ipc_core_id_t const target_core,
    ipc_doorbell_t* const target_doorbell,
    ipc_mode_t const mode,
    ipc_interrupt_t const* const interrupt)
{
    ipc_status_t status = IPC_OK;

    if (sender == NULL)
    {
        return IPC_E_NULL;
    }

    if (target_doorbell == NULL)
    {
        status = IPC_E_NULL;
    }
    else if ((mode != IPC_MODE_POLLING) && (mode != IPC_MODE_INTERRUPT))
    {
        status = IPC_E_INVALID_MODE;
    }
    else if (local_core == target_core)
    {
        status = IPC_E_SAME_CORE;
    }
    else if ((mode == IPC_MODE_INTERRUPT) && ((interrupt == NULL) || (interrupt->trigger == NULL)))
    {
        status = IPC_E_MISSING_INTERRUPT;
    }
    else
    {
        status = IPC_OK;
    }

    sender->local_core    = local_core;
    sender->target_core   = target_core;
    sender->mode          = mode;
    sender->status        = status;
    sender->doorbell      = target_doorbell;
    sender->interrupt     = interrupt;
    sender->notifications = 0U;
    sender->interrupts    = 0U;
    sender->rejected      = 0U;
    return status;
}

ipc_status_t ipc_sender_notify(ipc_sender_t* const sender, ipc_channel_id_t const channel)
{
    ipc_channel_mask_t const bit = ipc_channel_bit(channel);

    if (sender == NULL)
    {
        return IPC_E_NULL;
    }
    if (bit == 0U)
    {
        return ipc_sender_reject(sender, IPC_E_INVALID_CHANNEL);
    }
    return ipc_sender_notify_mask(sender, bit);
}

ipc_status_t ipc_sender_notify_mask(ipc_sender_t* const sender, ipc_channel_mask_t const channels)
{
    bool doorbell_was_idle;

    if (sender == NULL)
    {
        return IPC_E_NULL;
    }
    if (sender->status != IPC_OK)
    {
        return ipc_sender_reject(sender, sender->status);
    }
    if (channels == 0U)
    {
        return ipc_sender_reject(sender, IPC_E_INVALID_CHANNEL);
    }

    ipc_atomic_inc_relaxed(&sender->notifications);
    doorbell_was_idle = ipc_doorbell_ring(sender->doorbell, channels);
    if (doorbell_was_idle && (sender->mode == IPC_MODE_INTERRUPT))
    {
        sender->interrupt->trigger(sender->interrupt->ctx, sender->target_core);
        ipc_atomic_inc_relaxed(&sender->interrupts);
    }
    return IPC_OK;
}

void ipc_sender_get_stats(ipc_sender_t const* const sender, ipc_sender_stats_t* const stats)
{
    if ((sender != NULL) && (stats != NULL))
    {
        stats->notifications = ipc_atomic_load_relaxed(&sender->notifications);
        stats->interrupts    = ipc_atomic_load_relaxed(&sender->interrupts);
        stats->rejected      = ipc_atomic_load_relaxed(&sender->rejected);
    }
}

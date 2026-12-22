/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 Embedded SDV Lab */

#include "ipc/ipc_receiver.h"

#include "ipc/ipc_atomic.h"

static ipc_status_t ipc_receiver_check(
    ipc_doorbell_t const* const doorbell,
    ipc_mode_t const mode,
    ipc_task_t const* const notifier_task,
    ipc_channel_binding_t const* const bindings,
    size_t const binding_count)
{
    ipc_channel_mask_t seen = 0U;
    size_t i;

    if (doorbell == NULL)
    {
        return IPC_E_NULL;
    }
    if ((mode != IPC_MODE_POLLING) && (mode != IPC_MODE_INTERRUPT))
    {
        return IPC_E_INVALID_MODE;
    }
    if ((mode == IPC_MODE_INTERRUPT)
        && ((notifier_task == NULL) || (notifier_task->wakeup == NULL)))
    {
        return IPC_E_INVALID_BINDING;
    }
    if ((binding_count > IPC_MAX_CHANNELS) || ((bindings == NULL) && (binding_count != 0U)))
    {
        return IPC_E_INVALID_BINDING;
    }
    for (i = 0U; i < binding_count; ++i)
    {
        ipc_channel_binding_t const* const binding = &bindings[i];
        ipc_channel_mask_t const bit               = ipc_channel_bit(binding->channel);
        if (bit == 0U)
        {
            return IPC_E_INVALID_CHANNEL;
        }
        if ((binding->task == NULL) || (binding->task->wakeup == NULL) || ((seen & bit) != 0U))
        {
            return IPC_E_INVALID_BINDING;
        }
        if ((binding->source != NULL) && (binding->source->has_pending == NULL))
        {
            return IPC_E_INVALID_BINDING;
        }
        seen |= bit;
    }
    return IPC_OK;
}

ipc_status_t ipc_receiver_init(
    ipc_receiver_t* const receiver,
    ipc_core_id_t const local_core,
    ipc_doorbell_t* const local_doorbell,
    ipc_mode_t const mode,
    ipc_task_t const* const notifier_task,
    ipc_channel_binding_t const* const bindings,
    size_t const binding_count)
{
    if (receiver == NULL)
    {
        return IPC_E_NULL;
    }
    receiver->local_core            = local_core;
    receiver->mode                  = mode;
    receiver->doorbell              = local_doorbell;
    receiver->notifier_task         = notifier_task;
    receiver->bindings              = bindings;
    receiver->binding_count         = binding_count;
    receiver->interrupts            = 0U;
    receiver->unexpected_interrupts = 0U;
    receiver->runs                  = 0U;
    receiver->empty_runs            = 0U;
    receiver->wakeups               = 0U;
    receiver->status
        = ipc_receiver_check(local_doorbell, mode, notifier_task, bindings, binding_count);
    return receiver->status;
}

void ipc_receiver_on_interrupt(ipc_receiver_t* const receiver)
{
    if ((receiver == NULL) || (receiver->status != IPC_OK))
    {
        return;
    }
    if (receiver->mode == IPC_MODE_INTERRUPT)
    {
        ipc_atomic_inc_relaxed(&receiver->interrupts);
        receiver->notifier_task->wakeup(receiver->notifier_task->ctx);
    }
    else
    {
        ipc_atomic_inc_relaxed(&receiver->unexpected_interrupts);
    }
}

ipc_channel_mask_t ipc_receiver_run(ipc_receiver_t* const receiver)
{
    ipc_task_t const* woken[IPC_MAX_CHANNELS];
    size_t woken_count = 0U;
    ipc_channel_mask_t pending;
    size_t i;
    size_t j;

    if ((receiver == NULL) || (receiver->status != IPC_OK))
    {
        return 0U;
    }
    ipc_atomic_inc_relaxed(&receiver->runs);

    pending = ipc_doorbell_take(receiver->doorbell);
    for (i = 0U; i < receiver->binding_count; ++i)
    {
        ipc_channel_binding_t const* const binding = &receiver->bindings[i];
        if ((binding->source != NULL) && binding->source->has_pending(binding->source->ctx))
        {
            pending |= ipc_channel_bit(binding->channel);
        }
    }

    if (pending == 0U)
    {
        ipc_atomic_inc_relaxed(&receiver->empty_runs);
        return 0U;
    }

    /* Wake every affected task once, even if several of its channels are pending. */
    for (i = 0U; i < receiver->binding_count; ++i)
    {
        ipc_channel_binding_t const* const binding = &receiver->bindings[i];
        bool already_woken                         = false;

        if ((pending & ipc_channel_bit(binding->channel)) == 0U)
        {
            continue;
        }
        for (j = 0U; j < woken_count; ++j)
        {
            if (woken[j] == binding->task)
            {
                already_woken = true;
                break;
            }
        }
        if (!already_woken)
        {
            woken[woken_count] = binding->task;
            ++woken_count;
            binding->task->wakeup(binding->task->ctx);
            ipc_atomic_inc_relaxed(&receiver->wakeups);
        }
    }
    return pending;
}

void ipc_receiver_get_stats(ipc_receiver_t const* const receiver, ipc_receiver_stats_t* const stats)
{
    if ((receiver != NULL) && (stats != NULL))
    {
        stats->interrupts            = ipc_atomic_load_relaxed(&receiver->interrupts);
        stats->unexpected_interrupts = ipc_atomic_load_relaxed(&receiver->unexpected_interrupts);
        stats->runs                  = ipc_atomic_load_relaxed(&receiver->runs);
        stats->empty_runs            = ipc_atomic_load_relaxed(&receiver->empty_runs);
        stats->wakeups               = ipc_atomic_load_relaxed(&receiver->wakeups);
    }
}

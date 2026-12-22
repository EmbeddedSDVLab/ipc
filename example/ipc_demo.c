/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 Embedded SDV Lab */

/**
 * \file
 * Two-core simulation of the ipc layer on POSIX threads.
 *
 * Core 1 (sender) pushes timestamped samples into a single-producer,
 * single-consumer ring in "shared memory" and notifies core 0.
 * Core 0 (receiver) runs a notifier task that wakes the consumer task, which
 * drains the ring, checks the sequence and measures the latency.
 *
 * Scenarios:
 *  - polling        : doorbell + cyclic notifier task (no interrupt)
 *  - polling-source : no doorbell, notifier checks the ring directly (like an
 *                     existing queue that cannot be modified)
 *  - interrupt      : doorbell + simulated SGI waking the notifier task
 *
 * Usage: ipc_demo [polling|polling-source|interrupt|all] [sample_count]
 * Exit code 0 only if every scenario received all samples in order.
 */

#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

#include "ipc/ipc_atomic.h"
#include "ipc/ipc_receiver.h"
#include "ipc/ipc_sender.h"
#include "ipc/posix/ipc_posix.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CORE_RECEIVER       ((ipc_core_id_t)0U)
#define CORE_SENDER         ((ipc_core_id_t)1U)
#define CHANNEL_SAMPLES     ((ipc_channel_id_t)3U)
#define RING_SIZE           64U
#define NOTIFIER_PERIOD_US  1000U
#define DEFAULT_SAMPLES     500U
#define CONSUMER_TIMEOUT_US 2000000U

/* ----------------------- shared memory content --------------------------- */

typedef struct
{
    uint32_t seq;
    uint32_t reserved;
    uint64_t sent_ns;
} sample_t;

/** Single-producer single-consumer ring; head written by core 1, tail by core 0. */
typedef struct
{
    uint32_t head;
    uint32_t tail;
    sample_t items[RING_SIZE];
} spsc_ring_t;

typedef struct
{
    ipc_doorbell_t doorbell[2]; /* one per receiving core */
    spsc_ring_t ring_to_core0;
} shared_memory_t;

static bool ring_push(spsc_ring_t* const ring, sample_t const* const sample)
{
    uint32_t const head = ipc_atomic_load_relaxed(&ring->head);
    uint32_t const tail = ipc_atomic_load_acquire(&ring->tail);
    if ((head - tail) == RING_SIZE)
    {
        return false;
    }
    ring->items[head % RING_SIZE] = *sample;
    ipc_atomic_store_release(&ring->head, head + 1U);
    return true;
}

static bool ring_pop(spsc_ring_t* const ring, sample_t* const sample)
{
    uint32_t const tail = ipc_atomic_load_relaxed(&ring->tail);
    uint32_t const head = ipc_atomic_load_acquire(&ring->head);
    if (head == tail)
    {
        return false;
    }
    *sample = ring->items[tail % RING_SIZE];
    ipc_atomic_store_release(&ring->tail, tail + 1U);
    return true;
}

static bool ring_has_pending(void const* const ctx)
{
    spsc_ring_t const* const ring = (spsc_ring_t const*)ctx;
    return ipc_atomic_load_acquire(&ring->head) != ipc_atomic_load_acquire(&ring->tail);
}

/* ------------------------------ scenario -------------------------------- */

typedef struct
{
    char const* name;
    ipc_mode_t mode;
    bool use_doorbell;
} scenario_t;

typedef struct
{
    scenario_t const* scenario;
    uint32_t sample_count;

    shared_memory_t shm;

    /* core 1 */
    ipc_sender_t sender;
    ipc_interrupt_t interrupt;
    ipc_posix_irq_controller_t irq_controller;
    uint32_t full_retries;

    /* core 0 */
    ipc_receiver_t receiver;
    ipc_posix_irq_line_t irq_line;
    ipc_posix_event_t notifier_event;
    ipc_posix_event_t consumer_event;
    ipc_task_t notifier_task;
    ipc_task_t consumer_task;
    ipc_pending_source_t ring_source;
    ipc_channel_binding_t binding;
    uint32_t stop;

    /* results */
    uint32_t received;
    uint32_t out_of_order;
    uint32_t consumer_timeouts;
    uint32_t* latencies_us;
} context_t;

static uint32_t next_random(uint32_t* const state)
{
    *state = (*state * 1103515245U) + 12345U;
    return (*state >> 16) & 0x7FFFU;
}

/* Core 1: producer task. */
static void* sender_task(void* const arg)
{
    context_t* const ctx  = (context_t*)arg;
    uint32_t random_state = 42U;
    uint32_t i;

    for (i = 0U; i < ctx->sample_count; ++i)
    {
        sample_t sample;
        ipc_posix_sleep_us(100U + (next_random(&random_state) % 1400U)); /* aperiodic data */
        sample.seq      = i;
        sample.reserved = 0U;
        sample.sent_ns  = ipc_posix_now_ns();
        while (!ring_push(&ctx->shm.ring_to_core0, &sample))
        {
            ++ctx->full_retries;
            ipc_posix_sleep_us(50U);
        }
        if (ctx->scenario->use_doorbell)
        {
            (void)ipc_sender_notify(&ctx->sender, CHANNEL_SAMPLES);
        }
    }
    return NULL;
}

/* Core 0: inter-core ISR (runs on the simulated interrupt thread). */
static void receiver_isr(void* const arg)
{
    context_t* const ctx = (context_t*)arg;
    ipc_receiver_on_interrupt(&ctx->receiver);
}

/* Core 0: notifier task. Detects new data and wakes the consumer, never consumes. */
static void* notifier_task(void* const arg)
{
    context_t* const ctx = (context_t*)arg;

    while (ipc_atomic_load_acquire(&ctx->stop) == 0U)
    {
        if (ctx->scenario->mode == IPC_MODE_POLLING)
        {
            (void)ipc_receiver_run(&ctx->receiver);
            ipc_posix_sleep_us(NOTIFIER_PERIOD_US);
        }
        else if (ipc_posix_event_wait_us(&ctx->notifier_event, 100000U))
        {
            (void)ipc_receiver_run(&ctx->receiver);
        }
        else
        {
            /* idle timeout only used to observe the stop flag */
        }
    }
    return NULL;
}

/* Core 0: consumer task that owns the data. */
static void* consumer_task(void* const arg)
{
    context_t* const ctx = (context_t*)arg;

    while (ctx->received < ctx->sample_count)
    {
        sample_t sample;
        if (!ipc_posix_event_wait_us(&ctx->consumer_event, CONSUMER_TIMEOUT_US))
        {
            ++ctx->consumer_timeouts;
            break; /* a lost notification would end up here */
        }
        while (ring_pop(&ctx->shm.ring_to_core0, &sample))
        {
            uint64_t const latency_ns = ipc_posix_now_ns() - sample.sent_ns;
            if (sample.seq != ctx->received)
            {
                ++ctx->out_of_order;
            }
            ctx->latencies_us[ctx->received] = (uint32_t)(latency_ns / 1000U);
            ++ctx->received;
            if (ctx->received >= ctx->sample_count)
            {
                break;
            }
        }
    }
    return NULL;
}

static int compare_u32(void const* const a, void const* const b)
{
    uint32_t const x = *(uint32_t const*)a;
    uint32_t const y = *(uint32_t const*)b;
    return (x > y) - (x < y);
}

static bool run_scenario(scenario_t const* const scenario, uint32_t const sample_count)
{
    context_t* const ctx = (context_t*)calloc(1U, sizeof(context_t));
    pthread_t sender_thread;
    pthread_t notifier_thread;
    pthread_t consumer_thread;
    ipc_sender_stats_t sender_stats = {0U, 0U, 0U};
    ipc_receiver_stats_t rx_stats   = {0U, 0U, 0U, 0U, 0U};
    ipc_doorbell_stats_t bell_stats = {0U, 0U, 0U};
    uint64_t sum_us                 = 0U;
    uint32_t i;
    bool ok;

    if (ctx == NULL)
    {
        return false;
    }
    ctx->latencies_us = (uint32_t*)calloc(sample_count, sizeof(uint32_t));
    if (ctx->latencies_us == NULL)
    {
        free(ctx);
        return false;
    }
    ctx->scenario     = scenario;
    ctx->sample_count = sample_count;

    /* Owner core: initialize shared memory before the other core uses it. */
    ipc_doorbell_reset(&ctx->shm.doorbell[CORE_RECEIVER]);
    ipc_doorbell_reset(&ctx->shm.doorbell[CORE_SENDER]);

    /* Core 0 setup. */
    (void)ipc_posix_event_init(&ctx->notifier_event);
    (void)ipc_posix_event_init(&ctx->consumer_event);
    ctx->notifier_task           = ipc_posix_event_task(&ctx->notifier_event);
    ctx->consumer_task           = ipc_posix_event_task(&ctx->consumer_event);
    ctx->ring_source.has_pending = &ring_has_pending;
    ctx->ring_source.ctx         = &ctx->shm.ring_to_core0;
    ctx->binding.channel         = CHANNEL_SAMPLES;
    ctx->binding.task            = &ctx->consumer_task;
    ctx->binding.source          = scenario->use_doorbell ? NULL : &ctx->ring_source;
    if (ipc_receiver_init(
            &ctx->receiver,
            CORE_RECEIVER,
            &ctx->shm.doorbell[CORE_RECEIVER],
            scenario->mode,
            &ctx->notifier_task,
            &ctx->binding,
            1U)
        != IPC_OK)
    {
        (void)printf("receiver init failed\n");
        return false;
    }
    if (scenario->mode == IPC_MODE_INTERRUPT)
    {
        (void)ipc_posix_irq_line_start(&ctx->irq_line, &receiver_isr, ctx);
    }

    /* Core 1 setup. */
    ipc_posix_irq_controller_init(&ctx->irq_controller);
    ipc_posix_irq_controller_attach(&ctx->irq_controller, CORE_RECEIVER, &ctx->irq_line);
    ctx->interrupt = ipc_posix_irq_controller_interrupt(&ctx->irq_controller);
    if (ipc_sender_init(
            &ctx->sender,
            CORE_SENDER,
            CORE_RECEIVER,
            &ctx->shm.doorbell[CORE_RECEIVER],
            scenario->mode,
            (scenario->mode == IPC_MODE_INTERRUPT) ? &ctx->interrupt : NULL)
        != IPC_OK)
    {
        (void)printf("sender init failed\n");
        return false;
    }

    (void)pthread_create(&consumer_thread, NULL, &consumer_task, ctx);
    (void)pthread_create(&notifier_thread, NULL, &notifier_task, ctx);
    (void)pthread_create(&sender_thread, NULL, &sender_task, ctx);

    (void)pthread_join(sender_thread, NULL);
    (void)pthread_join(consumer_thread, NULL);
    ipc_atomic_store_release(&ctx->stop, 1U);
    (void)pthread_join(notifier_thread, NULL);
    if (scenario->mode == IPC_MODE_INTERRUPT)
    {
        ipc_posix_irq_line_stop(&ctx->irq_line);
    }

    ipc_sender_get_stats(&ctx->sender, &sender_stats);
    ipc_receiver_get_stats(&ctx->receiver, &rx_stats);
    ipc_doorbell_get_stats(&ctx->shm.doorbell[CORE_RECEIVER], &bell_stats);

    for (i = 0U; i < ctx->received; ++i)
    {
        sum_us += ctx->latencies_us[i];
    }
    qsort(ctx->latencies_us, ctx->received, sizeof(uint32_t), &compare_u32);

    ok = (ctx->received == sample_count) && (ctx->out_of_order == 0U)
         && (ctx->consumer_timeouts == 0U) && (sender_stats.rejected == 0U)
         && (rx_stats.unexpected_interrupts == 0U);

    (void)printf("\n== %s ==\n", scenario->name);
    (void)printf(
        "  received          : %u / %u (out of order %u, consumer timeouts %u)\n",
        (unsigned)ctx->received,
        (unsigned)sample_count,
        (unsigned)ctx->out_of_order,
        (unsigned)ctx->consumer_timeouts);
    if (ctx->received > 0U)
    {
        (void)printf(
            "  latency [us]      : avg %u, p50 %u, p99 %u, max %u\n",
            (unsigned)(sum_us / ctx->received),
            (unsigned)ctx->latencies_us[ctx->received / 2U],
            (unsigned)ctx->latencies_us[(ctx->received * 99U) / 100U],
            (unsigned)ctx->latencies_us[ctx->received - 1U]);
    }
    (void)printf(
        "  notifier          : runs %u, empty runs %u, consumer wakeups %u\n",
        (unsigned)rx_stats.runs,
        (unsigned)rx_stats.empty_runs,
        (unsigned)rx_stats.wakeups);
    (void)printf(
        "  sender            : notifications %u, interrupts %u, rejected %u\n",
        (unsigned)sender_stats.notifications,
        (unsigned)sender_stats.interrupts,
        (unsigned)sender_stats.rejected);
    (void)printf(
        "  doorbell          : rings %u, idle rings %u (coalesced %u), takes %u\n",
        (unsigned)bell_stats.rings,
        (unsigned)bell_stats.idle_rings,
        (unsigned)(bell_stats.rings - bell_stats.idle_rings),
        (unsigned)bell_stats.takes);
    (void)printf(
        "  isr               : %u (unexpected %u)\n",
        (unsigned)rx_stats.interrupts,
        (unsigned)rx_stats.unexpected_interrupts);
    (void)printf("  ring full retries : %u\n", (unsigned)ctx->full_retries);
    (void)printf("  result            : %s\n", ok ? "PASS" : "FAIL");

    ipc_posix_event_destroy(&ctx->notifier_event);
    ipc_posix_event_destroy(&ctx->consumer_event);
    free(ctx->latencies_us);
    free(ctx);
    return ok;
}

int main(int argc, char** argv)
{
    static scenario_t const scenarios[] = {
        {"polling (doorbell, notifier every 1 ms)", IPC_MODE_POLLING, true},
        {"polling-source (no doorbell, notifier checks the ring)", IPC_MODE_POLLING, false},
        {"interrupt (doorbell + simulated SGI)", IPC_MODE_INTERRUPT, true},
    };
    static char const* const keys[] = {"polling", "polling-source", "interrupt"};
    char const* const selection     = (argc > 1) ? argv[1] : "all";
    uint32_t const sample_count
        = (argc > 2) ? (uint32_t)strtoul(argv[2], NULL, 10) : DEFAULT_SAMPLES;
    bool all_ok = true;
    bool any    = false;
    size_t i;

    if (sample_count == 0U)
    {
        (void)printf("sample_count must be > 0\n");
        return 2;
    }
    for (i = 0U; i < (sizeof(scenarios) / sizeof(scenarios[0])); ++i)
    {
        if ((strcmp(selection, "all") == 0) || (strcmp(selection, keys[i]) == 0))
        {
            any    = true;
            all_ok = run_scenario(&scenarios[i], sample_count) && all_ok;
        }
    }
    if (!any)
    {
        (void)printf("usage: %s [polling|polling-source|interrupt|all] [sample_count]\n", argv[0]);
        return 2;
    }
    (void)printf("\n%s\n", all_ok ? "ALL PASS" : "FAILURES");
    return all_ok ? 0 : 1;
}

/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 Embedded SDV Lab */

#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

#include "ipc/posix/ipc_posix.h"

#include "ipc/ipc_atomic.h"

#include <errno.h>
#include <time.h>

/* ------------------------------ event ----------------------------------- */

int ipc_posix_event_init(ipc_posix_event_t* const event)
{
    int result = pthread_mutex_init(&event->mutex, NULL);
    if (result == 0)
    {
        result = pthread_cond_init(&event->cond, NULL);
    }
    event->signalled = false;
    event->signals   = 0U;
    return result;
}

void ipc_posix_event_destroy(ipc_posix_event_t* const event)
{
    (void)pthread_cond_destroy(&event->cond);
    (void)pthread_mutex_destroy(&event->mutex);
}

void ipc_posix_event_signal(void* const ctx)
{
    ipc_posix_event_t* const event = (ipc_posix_event_t*)ctx;
    (void)pthread_mutex_lock(&event->mutex);
    event->signalled = true;
    ++event->signals;
    (void)pthread_cond_signal(&event->cond);
    (void)pthread_mutex_unlock(&event->mutex);
}

void ipc_posix_event_wait(ipc_posix_event_t* const event)
{
    (void)pthread_mutex_lock(&event->mutex);
    while (!event->signalled)
    {
        (void)pthread_cond_wait(&event->cond, &event->mutex);
    }
    event->signalled = false;
    (void)pthread_mutex_unlock(&event->mutex);
}

bool ipc_posix_event_wait_us(ipc_posix_event_t* const event, uint32_t const timeout_us)
{
    struct timespec deadline;
    bool result;
    int rc = 0;

    (void)clock_gettime(CLOCK_REALTIME, &deadline);
    deadline.tv_sec += (time_t)(timeout_us / 1000000U);
    deadline.tv_nsec += (long)(timeout_us % 1000000U) * 1000L;
    if (deadline.tv_nsec >= 1000000000L)
    {
        deadline.tv_nsec -= 1000000000L;
        deadline.tv_sec += 1;
    }

    (void)pthread_mutex_lock(&event->mutex);
    while ((!event->signalled) && (rc != ETIMEDOUT))
    {
        rc = pthread_cond_timedwait(&event->cond, &event->mutex, &deadline);
    }
    result           = event->signalled;
    event->signalled = false;
    (void)pthread_mutex_unlock(&event->mutex);
    return result;
}

ipc_task_t ipc_posix_event_task(ipc_posix_event_t* const event)
{
    ipc_task_t task;
    task.wakeup = &ipc_posix_event_signal;
    task.ctx    = event;
    return task;
}

/* --------------------------- interrupt line ------------------------------ */

static void* ipc_posix_irq_thread(void* const arg)
{
    ipc_posix_irq_line_t* const line = (ipc_posix_irq_line_t*)arg;

    (void)pthread_mutex_lock(&line->mutex);
    for (;;)
    {
        while ((!line->pending) && line->running)
        {
            (void)pthread_cond_wait(&line->cond, &line->mutex);
        }
        if (!line->running)
        {
            break;
        }
        line->pending = false; /* acknowledge, like clearing the SGI pending bit */
        (void)pthread_mutex_unlock(&line->mutex);

        line->isr(line->isr_ctx);
        ipc_atomic_inc_relaxed(&line->serviced);

        (void)pthread_mutex_lock(&line->mutex);
    }
    (void)pthread_mutex_unlock(&line->mutex);
    return NULL;
}

int ipc_posix_irq_line_start(
    ipc_posix_irq_line_t* const line, ipc_posix_isr_fn const isr, void* const isr_ctx)
{
    int result;

    line->pending  = false;
    line->running  = true;
    line->started  = false;
    line->isr      = isr;
    line->isr_ctx  = isr_ctx;
    line->raised   = 0U;
    line->serviced = 0U;
    result         = pthread_mutex_init(&line->mutex, NULL);
    if (result == 0)
    {
        result = pthread_cond_init(&line->cond, NULL);
    }
    if (result == 0)
    {
        result = pthread_create(&line->thread, NULL, &ipc_posix_irq_thread, line);
    }
    line->started = (result == 0);
    return result;
}

void ipc_posix_irq_line_stop(ipc_posix_irq_line_t* const line)
{
    if (!line->started)
    {
        return;
    }
    (void)pthread_mutex_lock(&line->mutex);
    line->running = false;
    (void)pthread_cond_signal(&line->cond);
    (void)pthread_mutex_unlock(&line->mutex);
    (void)pthread_join(line->thread, NULL);
    (void)pthread_cond_destroy(&line->cond);
    (void)pthread_mutex_destroy(&line->mutex);
    line->started = false;
}

void ipc_posix_irq_line_raise(ipc_posix_irq_line_t* const line)
{
    (void)pthread_mutex_lock(&line->mutex);
    line->pending = true;
    ++line->raised;
    (void)pthread_cond_signal(&line->cond);
    (void)pthread_mutex_unlock(&line->mutex);
}

/* ------------------------- interrupt controller -------------------------- */

void ipc_posix_irq_controller_init(ipc_posix_irq_controller_t* const controller)
{
    uint32_t i;
    for (i = 0U; i < IPC_POSIX_MAX_CORES; ++i)
    {
        controller->lines[i] = NULL;
    }
}

void ipc_posix_irq_controller_attach(
    ipc_posix_irq_controller_t* const controller,
    ipc_core_id_t const core,
    ipc_posix_irq_line_t* const line)
{
    if (core < IPC_POSIX_MAX_CORES)
    {
        controller->lines[core] = line;
    }
}

void ipc_posix_irq_controller_trigger(void* const ctx, ipc_core_id_t const target_core)
{
    ipc_posix_irq_controller_t* const controller = (ipc_posix_irq_controller_t*)ctx;
    if ((target_core < IPC_POSIX_MAX_CORES) && (controller->lines[target_core] != NULL))
    {
        ipc_posix_irq_line_raise(controller->lines[target_core]);
    }
}

ipc_interrupt_t ipc_posix_irq_controller_interrupt(ipc_posix_irq_controller_t* const controller)
{
    ipc_interrupt_t irq;
    irq.trigger = &ipc_posix_irq_controller_trigger;
    irq.ctx     = controller;
    return irq;
}

/* ------------------------------- helpers -------------------------------- */

uint64_t ipc_posix_now_ns(void)
{
    struct timespec now;
    (void)clock_gettime(CLOCK_MONOTONIC, &now);
    return ((uint64_t)now.tv_sec * 1000000000ULL) + (uint64_t)now.tv_nsec;
}

void ipc_posix_sleep_us(uint32_t const us)
{
    struct timespec duration;
    duration.tv_sec  = (time_t)(us / 1000000U);
    duration.tv_nsec = (long)(us % 1000000U) * 1000L;
    while (nanosleep(&duration, &duration) != 0)
    {
        /* resume after signal interruption */
    }
}

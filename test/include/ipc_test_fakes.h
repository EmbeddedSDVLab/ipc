// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Embedded SDV Lab

#pragma once

#include "ipc/ipc_types.h"

#include <vector>

namespace ipc_test
{

/** Counts wakeups. Not copyable: the handle points to the object. */
struct FakeTask
{
    FakeTask()                           = default;
    FakeTask(FakeTask const&)            = delete;
    FakeTask& operator=(FakeTask const&) = delete;

    static void wake(void* const ctx) { ++static_cast<FakeTask*>(ctx)->count; }

    int count = 0;
    ipc_task_t handle{&FakeTask::wake, this};
};

/** Records the target cores of raised interrupts. */
struct FakeInterrupt
{
    FakeInterrupt()                                = default;
    FakeInterrupt(FakeInterrupt const&)            = delete;
    FakeInterrupt& operator=(FakeInterrupt const&) = delete;

    static void trigger(void* const ctx, ipc_core_id_t const target)
    { static_cast<FakeInterrupt*>(ctx)->targets.push_back(target); }

    std::vector<ipc_core_id_t> targets;
    ipc_interrupt_t handle{&FakeInterrupt::trigger, this};
};

/** Pending source controlled by the test. */
struct FakeSource
{
    FakeSource()                             = default;
    FakeSource(FakeSource const&)            = delete;
    FakeSource& operator=(FakeSource const&) = delete;

    static bool hasPending(void const* const ctx)
    {
        auto const* const self = static_cast<FakeSource const*>(ctx);
        ++self->checks;
        return self->pending;
    }

    bool pending       = false;
    mutable int checks = 0;
    ipc_pending_source_t handle{&FakeSource::hasPending, this};
};

} // namespace ipc_test

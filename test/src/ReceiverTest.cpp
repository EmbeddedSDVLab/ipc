// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Embedded SDV Lab

#include "ipc/ipc_receiver.h"

#include "ipc_test_fakes.h"

#include <gtest/gtest.h>

namespace
{
using ipc_test::FakeSource;
using ipc_test::FakeTask;

constexpr ipc_core_id_t LOCAL = 0U;

class ReceiverTest : public ::testing::Test
{
protected:
    ipc_doorbell_t bell = IPC_DOORBELL_INIT;
    FakeTask notifier;
    FakeTask taskA;
    FakeTask taskB;
    FakeSource source;
    ipc_receiver_t rx{};

    ipc_receiver_stats_t stats()
    {
        ipc_receiver_stats_t s{};
        ipc_receiver_get_stats(&rx, &s);
        return s;
    }
};

TEST_F(ReceiverTest, RunWakesOnlyTasksOfPendingChannels)
{
    ipc_channel_binding_t const bindings[] = {
        {1U, &taskA.handle, nullptr},
        {2U, &taskB.handle, nullptr},
    };
    ASSERT_EQ(
        IPC_OK,
        ipc_receiver_init(&rx, LOCAL, &bell, IPC_MODE_POLLING, &notifier.handle, bindings, 2U));

    (void)ipc_doorbell_ring(&bell, ipc_channel_bit(2U));
    EXPECT_EQ(ipc_channel_bit(2U), ipc_receiver_run(&rx));

    EXPECT_EQ(0, taskA.count);
    EXPECT_EQ(1, taskB.count);
    EXPECT_EQ(0U, ipc_doorbell_peek(&bell));
}

TEST_F(ReceiverTest, TaskSharedByChannelsIsWokenOnce)
{
    ipc_channel_binding_t const bindings[] = {
        {0U, &taskA.handle, nullptr},
        {7U, &taskA.handle, nullptr},
        {9U, &taskB.handle, nullptr},
    };
    ASSERT_EQ(
        IPC_OK,
        ipc_receiver_init(&rx, LOCAL, &bell, IPC_MODE_POLLING, &notifier.handle, bindings, 3U));

    (void)ipc_doorbell_ring(&bell, ipc_channel_bit(0U) | ipc_channel_bit(7U) | ipc_channel_bit(9U));
    (void)ipc_receiver_run(&rx);

    EXPECT_EQ(1, taskA.count);
    EXPECT_EQ(1, taskB.count);
    EXPECT_EQ(2U, stats().wakeups);
}

TEST_F(ReceiverTest, PendingSourceIsCheckedWithoutDoorbell)
{
    ipc_channel_binding_t const bindings[] = {{4U, &taskA.handle, &source.handle}};
    ASSERT_EQ(
        IPC_OK,
        ipc_receiver_init(&rx, LOCAL, &bell, IPC_MODE_POLLING, &notifier.handle, bindings, 1U));

    EXPECT_EQ(0U, ipc_receiver_run(&rx));
    EXPECT_EQ(0, taskA.count);

    source.pending = true;
    EXPECT_EQ(ipc_channel_bit(4U), ipc_receiver_run(&rx));
    EXPECT_EQ(1, taskA.count);
    EXPECT_EQ(2, source.checks);
}

TEST_F(ReceiverTest, EmptyRunIsCounted)
{
    ipc_channel_binding_t const bindings[] = {{1U, &taskA.handle, nullptr}};
    ASSERT_EQ(
        IPC_OK,
        ipc_receiver_init(&rx, LOCAL, &bell, IPC_MODE_POLLING, &notifier.handle, bindings, 1U));

    EXPECT_EQ(0U, ipc_receiver_run(&rx));
    EXPECT_EQ(0U, ipc_receiver_run(&rx));

    auto const s = stats();
    EXPECT_EQ(2U, s.runs);
    EXPECT_EQ(2U, s.empty_runs);
    EXPECT_EQ(0U, s.wakeups);
}

TEST_F(ReceiverTest, DoorbellBitWithoutBindingWakesNobody)
{
    ipc_channel_binding_t const bindings[] = {{1U, &taskA.handle, nullptr}};
    ASSERT_EQ(
        IPC_OK,
        ipc_receiver_init(&rx, LOCAL, &bell, IPC_MODE_POLLING, &notifier.handle, bindings, 1U));

    (void)ipc_doorbell_ring(&bell, ipc_channel_bit(20U));
    EXPECT_EQ(ipc_channel_bit(20U), ipc_receiver_run(&rx));
    EXPECT_EQ(0, taskA.count);
}

TEST_F(ReceiverTest, InterruptWakesNotifierInInterruptMode)
{
    ipc_channel_binding_t const bindings[] = {{1U, &taskA.handle, nullptr}};
    ASSERT_EQ(
        IPC_OK,
        ipc_receiver_init(&rx, LOCAL, &bell, IPC_MODE_INTERRUPT, &notifier.handle, bindings, 1U));

    ipc_receiver_on_interrupt(&rx);

    EXPECT_EQ(1, notifier.count);
    EXPECT_EQ(0, taskA.count); // the ISR only wakes the notifier task
    EXPECT_EQ(1U, stats().interrupts);
}

TEST_F(ReceiverTest, InterruptInPollingModeIsOnlyCounted)
{
    ipc_channel_binding_t const bindings[] = {{1U, &taskA.handle, nullptr}};
    ASSERT_EQ(
        IPC_OK,
        ipc_receiver_init(&rx, LOCAL, &bell, IPC_MODE_POLLING, &notifier.handle, bindings, 1U));

    ipc_receiver_on_interrupt(&rx);

    EXPECT_EQ(0, notifier.count);
    EXPECT_EQ(1U, stats().unexpected_interrupts);
}

TEST_F(ReceiverTest, InvalidBindingsAreRejected)
{
    ipc_channel_binding_t const duplicate[] = {
        {1U, &taskA.handle, nullptr},
        {1U, &taskB.handle, nullptr},
    };
    EXPECT_EQ(
        IPC_E_INVALID_BINDING,
        ipc_receiver_init(&rx, LOCAL, &bell, IPC_MODE_POLLING, &notifier.handle, duplicate, 2U));
    (void)ipc_doorbell_ring(&bell, 1U);
    EXPECT_EQ(0U, ipc_receiver_run(&rx)); // invalid receiver does nothing
    EXPECT_EQ(1U, ipc_doorbell_peek(&bell));

    ipc_channel_binding_t const noTask[] = {{1U, nullptr, nullptr}};
    EXPECT_EQ(
        IPC_E_INVALID_BINDING,
        ipc_receiver_init(&rx, LOCAL, &bell, IPC_MODE_POLLING, &notifier.handle, noTask, 1U));

    ipc_channel_binding_t const badChannel[] = {{40U, &taskA.handle, nullptr}};
    EXPECT_EQ(
        IPC_E_INVALID_CHANNEL,
        ipc_receiver_init(&rx, LOCAL, &bell, IPC_MODE_POLLING, &notifier.handle, badChannel, 1U));

    EXPECT_EQ(
        IPC_E_INVALID_BINDING,
        ipc_receiver_init(&rx, LOCAL, &bell, IPC_MODE_POLLING, &notifier.handle, nullptr, 1U));
    EXPECT_EQ(
        IPC_E_INVALID_BINDING,
        ipc_receiver_init(&rx, LOCAL, &bell, IPC_MODE_INTERRUPT, nullptr, nullptr, 0U));
    EXPECT_EQ(
        IPC_E_NULL, ipc_receiver_init(&rx, LOCAL, nullptr, IPC_MODE_POLLING, nullptr, nullptr, 0U));
}

} // namespace

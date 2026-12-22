// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Embedded SDV Lab

#include "ipc/ipc_sender.h"

#include "ipc_test_fakes.h"

#include <gtest/gtest.h>

namespace
{
using ipc_test::FakeInterrupt;

constexpr ipc_core_id_t LOCAL  = 1U;
constexpr ipc_core_id_t REMOTE = 0U;

class SenderTest : public ::testing::Test
{
protected:
    ipc_doorbell_t remoteBell = IPC_DOORBELL_INIT;
    FakeInterrupt irq;
    ipc_sender_t sender{};

    ipc_sender_stats_t stats()
    {
        ipc_sender_stats_t s{};
        ipc_sender_get_stats(&sender, &s);
        return s;
    }
};

TEST_F(SenderTest, SameCoreIsRejected)
{
    EXPECT_EQ(
        IPC_E_SAME_CORE,
        ipc_sender_init(&sender, LOCAL, LOCAL, &remoteBell, IPC_MODE_POLLING, nullptr));
    EXPECT_EQ(IPC_E_SAME_CORE, ipc_sender_notify(&sender, 0U));
    EXPECT_EQ(0U, ipc_doorbell_peek(&remoteBell));
    EXPECT_EQ(1U, stats().rejected);
}

TEST_F(SenderTest, InterruptModeRequiresDriver)
{
    EXPECT_EQ(
        IPC_E_MISSING_INTERRUPT,
        ipc_sender_init(&sender, LOCAL, REMOTE, &remoteBell, IPC_MODE_INTERRUPT, nullptr));

    ipc_interrupt_t const noTrigger{nullptr, nullptr};
    EXPECT_EQ(
        IPC_E_MISSING_INTERRUPT,
        ipc_sender_init(&sender, LOCAL, REMOTE, &remoteBell, IPC_MODE_INTERRUPT, &noTrigger));
}

TEST_F(SenderTest, InvalidArgumentsAreRejected)
{
    EXPECT_EQ(
        IPC_E_NULL,
        ipc_sender_init(nullptr, LOCAL, REMOTE, &remoteBell, IPC_MODE_POLLING, nullptr));
    EXPECT_EQ(
        IPC_E_NULL, ipc_sender_init(&sender, LOCAL, REMOTE, nullptr, IPC_MODE_POLLING, nullptr));
    EXPECT_EQ(
        IPC_E_INVALID_MODE,
        ipc_sender_init(&sender, LOCAL, REMOTE, &remoteBell, static_cast<ipc_mode_t>(7), nullptr));
    EXPECT_EQ(IPC_E_NULL, ipc_sender_notify(nullptr, 0U));
}

TEST_F(SenderTest, PollingModeOnlyRingsDoorbell)
{
    ASSERT_EQ(
        IPC_OK,
        ipc_sender_init(&sender, LOCAL, REMOTE, &remoteBell, IPC_MODE_POLLING, &irq.handle));

    EXPECT_EQ(IPC_OK, ipc_sender_notify(&sender, 4U));
    EXPECT_EQ(IPC_OK, ipc_sender_notify(&sender, 6U));

    EXPECT_TRUE(irq.targets.empty());
    EXPECT_EQ(ipc_channel_bit(4U) | ipc_channel_bit(6U), ipc_doorbell_peek(&remoteBell));
    EXPECT_EQ(2U, stats().notifications);
    EXPECT_EQ(0U, stats().interrupts);
}

TEST_F(SenderTest, InterruptModeTriggersOnlyOnIdleTransition)
{
    ASSERT_EQ(
        IPC_OK,
        ipc_sender_init(&sender, LOCAL, REMOTE, &remoteBell, IPC_MODE_INTERRUPT, &irq.handle));

    EXPECT_EQ(IPC_OK, ipc_sender_notify(&sender, 1U));
    EXPECT_EQ(IPC_OK, ipc_sender_notify(&sender, 2U)); // coalesced: receiver not served yet
    ASSERT_EQ(1U, irq.targets.size());
    EXPECT_EQ(REMOTE, irq.targets[0]);

    (void)ipc_doorbell_take(&remoteBell); // receiver consumed the doorbell
    EXPECT_EQ(IPC_OK, ipc_sender_notify(&sender, 2U));
    EXPECT_EQ(2U, irq.targets.size());

    auto const s = stats();
    EXPECT_EQ(3U, s.notifications);
    EXPECT_EQ(2U, s.interrupts);
}

TEST_F(SenderTest, InvalidChannelIsRejected)
{
    ASSERT_EQ(
        IPC_OK,
        ipc_sender_init(&sender, LOCAL, REMOTE, &remoteBell, IPC_MODE_INTERRUPT, &irq.handle));

    EXPECT_EQ(IPC_E_INVALID_CHANNEL, ipc_sender_notify(&sender, 32U));
    EXPECT_EQ(IPC_E_INVALID_CHANNEL, ipc_sender_notify_mask(&sender, 0U));
    EXPECT_TRUE(irq.targets.empty());
    EXPECT_EQ(2U, stats().rejected);
}

TEST_F(SenderTest, NotifyMaskSetsSeveralChannels)
{
    ASSERT_EQ(
        IPC_OK,
        ipc_sender_init(&sender, LOCAL, REMOTE, &remoteBell, IPC_MODE_INTERRUPT, &irq.handle));

    EXPECT_EQ(IPC_OK, ipc_sender_notify_mask(&sender, 0x0000000FU));
    EXPECT_EQ(0x0000000FU, ipc_doorbell_peek(&remoteBell));
    EXPECT_EQ(1U, irq.targets.size());
}

} // namespace

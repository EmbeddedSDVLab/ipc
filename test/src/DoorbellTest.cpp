// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Embedded SDV Lab

#include "ipc/ipc_doorbell.h"

#include <gtest/gtest.h>

namespace
{

class DoorbellTest : public ::testing::Test
{
protected:
    ipc_doorbell_t bell = IPC_DOORBELL_INIT;

    ipc_doorbell_stats_t stats()
    {
        ipc_doorbell_stats_t s{};
        ipc_doorbell_get_stats(&bell, &s);
        return s;
    }
};

TEST_F(DoorbellTest, FirstRingReportsIdleTransition)
{
    EXPECT_TRUE(ipc_doorbell_ring(&bell, ipc_channel_bit(2U)));
    EXPECT_EQ(ipc_channel_bit(2U), ipc_doorbell_peek(&bell));
}

TEST_F(DoorbellTest, RingWhileBusyIsCoalesced)
{
    EXPECT_TRUE(ipc_doorbell_ring(&bell, ipc_channel_bit(0U)));
    EXPECT_FALSE(ipc_doorbell_ring(&bell, ipc_channel_bit(5U)));
    EXPECT_FALSE(ipc_doorbell_ring(&bell, ipc_channel_bit(0U)));

    auto const s = stats();
    EXPECT_EQ(3U, s.rings);
    EXPECT_EQ(1U, s.idle_rings);
}

TEST_F(DoorbellTest, TakeReturnsUnionAndClears)
{
    (void)ipc_doorbell_ring(&bell, ipc_channel_bit(1U));
    (void)ipc_doorbell_ring(&bell, ipc_channel_bit(31U));

    EXPECT_EQ(ipc_channel_bit(1U) | ipc_channel_bit(31U), ipc_doorbell_take(&bell));
    EXPECT_EQ(0U, ipc_doorbell_peek(&bell));
    EXPECT_EQ(0U, ipc_doorbell_take(&bell));
    EXPECT_EQ(1U, stats().takes);
}

TEST_F(DoorbellTest, RingAfterTakeSignalsAgain)
{
    EXPECT_TRUE(ipc_doorbell_ring(&bell, ipc_channel_bit(3U)));
    (void)ipc_doorbell_take(&bell);
    EXPECT_TRUE(ipc_doorbell_ring(&bell, ipc_channel_bit(3U)));
}

TEST_F(DoorbellTest, EmptyMaskAndNullAreIgnored)
{
    EXPECT_FALSE(ipc_doorbell_ring(&bell, 0U));
    EXPECT_FALSE(ipc_doorbell_ring(nullptr, 1U));
    EXPECT_EQ(0U, ipc_doorbell_take(nullptr));
    EXPECT_EQ(0U, ipc_doorbell_peek(nullptr));
    EXPECT_EQ(0U, stats().rings);
}

TEST_F(DoorbellTest, ResetClearsBitsAndStats)
{
    (void)ipc_doorbell_ring(&bell, 0xFFU);
    (void)ipc_doorbell_take(&bell);
    (void)ipc_doorbell_ring(&bell, 0x1U);

    ipc_doorbell_reset(&bell);

    auto const s = stats();
    EXPECT_EQ(0U, ipc_doorbell_peek(&bell));
    EXPECT_EQ(0U, s.rings);
    EXPECT_EQ(0U, s.idle_rings);
    EXPECT_EQ(0U, s.takes);
}

TEST(ChannelBitTest, OutOfRangeChannelHasNoBit)
{
    EXPECT_EQ(1U, ipc_channel_bit(0U));
    EXPECT_EQ(0x80000000U, ipc_channel_bit(31U));
    EXPECT_EQ(0U, ipc_channel_bit(32U));
    EXPECT_EQ(0U, ipc_channel_bit(255U));
}

} // namespace

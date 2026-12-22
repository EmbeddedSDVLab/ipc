// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Embedded SDV Lab

/**
 * Concurrency test with real threads: three sender "cores" notify one receiver
 * core in both modes. A lost notification leaves the consumer waiting after
 * the last update, which the test detects with a timeout.
 */

#include "ipc/ipc_atomic.h"
#include "ipc/ipc_receiver.h"
#include "ipc/ipc_sender.h"
#include "ipc/posix/ipc_posix.h"

#include <gtest/gtest.h>

#include <array>
#include <thread>
#include <vector>

namespace
{

constexpr ipc_core_id_t RECEIVER_CORE = 0U;
constexpr size_t SENDER_COUNT         = 3U;
constexpr uint32_t UPDATES_PER_SENDER = 20000U;
constexpr uint32_t WAIT_TIMEOUT_US    = 3000000U;

struct Shared
{
    ipc_doorbell_t bell = IPC_DOORBELL_INIT;
    std::array<uint32_t, SENDER_COUNT> produced{};
};

class CrossCoreStressTest : public ::testing::TestWithParam<ipc_mode_t>
{};

void receiverIsr(void* const ctx) { ipc_receiver_on_interrupt(static_cast<ipc_receiver_t*>(ctx)); }

TEST_P(CrossCoreStressTest, NoNotificationIsLost)
{
    ipc_mode_t const mode = GetParam();
    Shared shm;
    uint32_t stop = 0U;

    ipc_posix_event_t notifierEvent;
    ipc_posix_event_t consumerEvent;
    ASSERT_EQ(0, ipc_posix_event_init(&notifierEvent));
    ASSERT_EQ(0, ipc_posix_event_init(&consumerEvent));
    ipc_task_t const notifierTask = ipc_posix_event_task(&notifierEvent);
    ipc_task_t const consumerTask = ipc_posix_event_task(&consumerEvent);

    // One consumer task owns all channels (also exercises wakeup de-duplication).
    std::array<ipc_channel_binding_t, SENDER_COUNT> bindings{};
    for (size_t i = 0U; i < SENDER_COUNT; ++i)
    {
        bindings[i]
            = ipc_channel_binding_t{static_cast<ipc_channel_id_t>(i), &consumerTask, nullptr};
    }
    ipc_receiver_t rx{};
    ASSERT_EQ(
        IPC_OK,
        ipc_receiver_init(
            &rx, RECEIVER_CORE, &shm.bell, mode, &notifierTask, bindings.data(), bindings.size()));

    ipc_posix_irq_line_t line{};
    ipc_posix_irq_controller_t controller;
    ipc_posix_irq_controller_init(&controller);
    if (mode == IPC_MODE_INTERRUPT)
    {
        ASSERT_EQ(0, ipc_posix_irq_line_start(&line, &receiverIsr, &rx));
        ipc_posix_irq_controller_attach(&controller, RECEIVER_CORE, &line);
    }
    ipc_interrupt_t const irq = ipc_posix_irq_controller_interrupt(&controller);

    std::array<ipc_sender_t, SENDER_COUNT> senders{};
    for (size_t i = 0U; i < SENDER_COUNT; ++i)
    {
        ASSERT_EQ(
            IPC_OK,
            ipc_sender_init(
                &senders[i],
                static_cast<ipc_core_id_t>(i + 1U),
                RECEIVER_CORE,
                &shm.bell,
                mode,
                (mode == IPC_MODE_INTERRUPT) ? &irq : nullptr));
    }

    std::thread notifier(
        [&]
        {
            while (ipc_atomic_load_acquire(&stop) == 0U)
            {
                if (mode == IPC_MODE_POLLING)
                {
                    (void)ipc_receiver_run(&rx);
                    ipc_posix_sleep_us(200U);
                }
                else if (ipc_posix_event_wait_us(&notifierEvent, 50000U))
                {
                    (void)ipc_receiver_run(&rx);
                }
            }
        });

    bool consumerTimedOut = false;
    std::thread consumer(
        [&]
        {
            std::array<uint32_t, SENDER_COUNT> seen{};
            for (;;)
            {
                bool done = true;
                for (size_t i = 0U; i < SENDER_COUNT; ++i)
                {
                    done = done && (seen[i] == UPDATES_PER_SENDER);
                }
                if (done)
                {
                    break;
                }
                if (!ipc_posix_event_wait_us(&consumerEvent, WAIT_TIMEOUT_US))
                {
                    consumerTimedOut = true;
                    break;
                }
                for (size_t i = 0U; i < SENDER_COUNT; ++i)
                {
                    seen[i] = ipc_atomic_load_acquire(&shm.produced[i]);
                }
            }
        });

    std::vector<std::thread> producers;
    for (size_t i = 0U; i < SENDER_COUNT; ++i)
    {
        producers.emplace_back(
            [&, i]
            {
                for (uint32_t k = 1U; k <= UPDATES_PER_SENDER; ++k)
                {
                    ipc_atomic_store_release(&shm.produced[i], k);
                    ASSERT_EQ(
                        IPC_OK, ipc_sender_notify(&senders[i], static_cast<ipc_channel_id_t>(i)));
                    if ((k % 1024U) == 0U)
                    {
                        std::this_thread::yield();
                    }
                }
            });
    }

    for (auto& p : producers)
    {
        p.join();
    }
    consumer.join();
    ipc_atomic_store_release(&stop, 1U);
    notifier.join();
    if (mode == IPC_MODE_INTERRUPT)
    {
        ipc_posix_irq_line_stop(&line);
    }

    EXPECT_FALSE(consumerTimedOut) << "a notification was lost";

    ipc_doorbell_stats_t bell{};
    ipc_doorbell_get_stats(&shm.bell, &bell);
    EXPECT_EQ(SENDER_COUNT * UPDATES_PER_SENDER, bell.rings);

    uint32_t interrupts = 0U;
    for (auto const& s : senders)
    {
        ipc_sender_stats_t st{};
        ipc_sender_get_stats(&s, &st);
        EXPECT_EQ(UPDATES_PER_SENDER, st.notifications);
        EXPECT_EQ(0U, st.rejected);
        interrupts += st.interrupts;
    }
    if (mode == IPC_MODE_INTERRUPT)
    {
        // Every idle->busy transition raised exactly one interrupt.
        EXPECT_EQ(bell.idle_rings, interrupts);
        EXPECT_GT(interrupts, 0U);
    }
    else
    {
        EXPECT_EQ(0U, interrupts);
    }

    ipc_posix_event_destroy(&notifierEvent);
    ipc_posix_event_destroy(&consumerEvent);
}

INSTANTIATE_TEST_SUITE_P(
    BothModes,
    CrossCoreStressTest,
    ::testing::Values(IPC_MODE_POLLING, IPC_MODE_INTERRUPT),
    [](::testing::TestParamInfo<ipc_mode_t> const& info)
    { return (info.param == IPC_MODE_POLLING) ? "Polling" : "Interrupt"; });

} // namespace

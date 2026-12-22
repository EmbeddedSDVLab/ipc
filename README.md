# ipc: cross-core notification layer

`ipc` tells a task on one core that another core has published new data in
shared memory. It is written in C99, depends only on the C standard library and
the GCC/Clang `__atomic` builtins, and supports two modes:

| Mode | How the receiving core finds new data | Hardware needed |
| --- | --- | --- |
| `IPC_MODE_POLLING` | A notifier task runs cyclically and checks the doorbell (and optional pending sources). | none |
| `IPC_MODE_INTERRUPT` | The sender raises a software generated inter-core interrupt when the doorbell becomes busy; the ISR wakes the notifier task. | inter-core interrupt (SGI) |

In both modes the notifier task only **detects and wakes**; the consumer task
that owns the data reads it. The layer is **cross-core only**: a sender whose
local and target cores are equal is rejected (`IPC_E_SAME_CORE`).

`ipc` does not move payload. Payload stays in your own shared-memory structure
(a queue, a ring, a data unit, a middleware cluster queue...). `ipc` only
carries "channel N has news".

## How it works

```
 Core 1 (sender)                    Shared memory                  Core 0 (receiver)
 ───────────────                    ─────────────                  ─────────────────
 push payload ──────────────────►   ring / queue
 ipc_sender_notify(ch) ─ fetch_or ► doorbell[core0] |= bit(ch)
   └ only if doorbell was idle
     and mode == INTERRUPT: trigger SGI ──────────────────────────► ISR:
                                                                    ipc_receiver_on_interrupt()
                                                                      └ wake notifier task
                                                                   Notifier task:
                                                                    ipc_receiver_run()
                                                                      bits = exchange(doorbell, 0)
                                                                      bits |= pending sources
                                                                      wake each bound task once
                                                                   Consumer task:
                                                                    wait event; drain ring / queue
```

- **Doorbell** (`ipc_doorbell_t`): one 32-bit pending-channel mask per receiving
  core, in shared memory. Senders `fetch_or`, the notifier `exchange(0)`.
- **Interrupt coalescing**: an interrupt is raised only on the idle-to-busy
  transition of the doorbell. While the doorbell is busy, the receiver has not
  taken it yet and will see later bits with the same take. This bounds the
  interrupt rate without losing notifications.
- **No lost wakeups**: wake handles must latch (event flag, binary semaphore,
  task notification). The consumer drains its data completely after each
  wakeup; data that arrives later rings the doorbell again.
- **Pending sources** (`ipc_pending_source_t`): optional per-channel check run
  by the notifier, for producers that do not call `ipc_sender_notify`, e.g. an
  unmodified OpenBSW middleware queue. Usable in both modes, typically with
  polling.

## Layout

```
ipc/
├── include/ipc/          public API
│   ├── ipc_types.h       ids, modes, status, platform hook types
│   ├── ipc_atomic.h      32-bit atomics (port here for other compilers)
│   ├── ipc_doorbell.h    shared-memory doorbell
│   ├── ipc_sender.h      sending side
│   └── ipc_receiver.h    notifier task logic
├── src/                  implementation
├── platform/posix/       pthread platform for host simulation and tests
├── example/ipc_demo.c    two-core demo, all scenarios
├── config/schema/        configuration schema (JSON Schema in YAML)
├── config/examples/      sample configurations of the demo
├── tools/ipc_config.py   validator and mode resolver (+ its unit tests)
├── doc/swad.md           software architecture description
└── test/                 GoogleTest unit and stress tests
```

## Integration on a target

### 1. Shared memory

Place one `ipc_doorbell_t` per receiving core in RAM that all cores access
coherently (shared/non-cached section, or coherent cache). The owner core
initializes it before the other cores start using it, either statically with
`IPC_DOORBELL_INIT` in a zero-initialized section or with
`ipc_doorbell_reset()` followed by your startup barrier.

```c
/* linker script places .ipc_shared in the shared RAM region */
__attribute__((section(".ipc_shared"))) ipc_doorbell_t g_doorbell[CORE_COUNT];
```

### 2. Platform hooks

| Hook | Called from | Implement with |
| --- | --- | --- |
| `ipc_interrupt_t.trigger(ctx, target_core)` | sending task (interrupt mode) | inter-core interrupt request of the device: GIC SGI on Cortex-A/R, a general purpose service request on AURIX, a messaging unit or hardware semaphore interrupt on other multicore MCUs |
| notifier `ipc_task_t.wakeup(ctx)` | inter-core ISR (interrupt mode) | ISR-safe latched signal: `vTaskNotifyGiveFromISR` (FreeRTOS), `tx_event_flags_set` (ThreadX) |
| consumer `ipc_task_t.wakeup(ctx)` | notifier task | latched signal: `xTaskNotifyGive`, `tx_event_flags_set`, an async event... |
| `ipc_pending_source_t.has_pending(ctx)` | notifier task | cheap emptiness check of your data structure |

Example for FreeRTOS:

```c
static void wake_task(void* ctx) { xTaskNotifyGive((TaskHandle_t)ctx); }

static void wake_task_from_isr(void* ctx)
{
    BaseType_t woken = pdFALSE;
    vTaskNotifyGiveFromISR((TaskHandle_t)ctx, &woken);
    portYIELD_FROM_ISR(woken);
}
```

### 3. Sending core

```c
static ipc_sender_t s_to_core0;
static ipc_interrupt_t const s_irq = {&platform_trigger_sgi, NULL};

void sender_init(void)
{
    (void)ipc_sender_init(&s_to_core0, CORE_1, CORE_0, &g_doorbell[CORE_0],
                          IPC_MODE_INTERRUPT, &s_irq); /* NULL driver allowed in polling */
}

void publish_sample(sample_t const* s)
{
    ring_push(&g_shared.ring_to_core0, s); /* publish payload first */
    (void)ipc_sender_notify(&s_to_core0, CH_SAMPLES);
}
```

### 4. Receiving core

```c
static ipc_task_t s_notifier = {&wake_task_from_isr, NULL}; /* ctx = notifier handle */
static ipc_task_t s_consumer = {&wake_task, NULL};          /* ctx = consumer handle */
static ipc_channel_binding_t const s_bindings[] = {
    {CH_SAMPLES, &s_consumer, NULL},
};
static ipc_receiver_t s_rx;

void receiver_init(void)
{
    (void)ipc_receiver_init(&s_rx, CORE_0, &g_doorbell[CORE_0], IPC_MODE_INTERRUPT,
                            &s_notifier, s_bindings, 1U);
}

void inter_core_isr(void) { ipc_receiver_on_interrupt(&s_rx); } /* clear the SGI first */

void notifier_task(void* arg)
{
    for (;;)
    {
        /* interrupt mode: wait for the ISR; polling mode: vTaskDelay(period) instead */
        (void)ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        (void)ipc_receiver_run(&s_rx);
    }
}

void consumer_task(void* arg)
{
    sample_t s;
    for (;;)
    {
        (void)ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        while (ring_pop(&g_shared.ring_to_core0, &s)) { handle(&s); }
    }
}
```

Sender and receiver of one doorbell must use the same mode.

## Configuration

A YAML file describes the cores, the shared memory, one receiver per receiving
core and the channels. `ipc/config/schema/ipc_config.schema.yaml` defines the
format; `ipc/tools/ipc_config.py` validates it and resolves the mode:

```sh
python ipc/tools/ipc_config.py ipc/config/examples/ipc_demo_auto.yaml
python ipc/tools/ipc_config.py my_ecu.yaml --strict --resolved-out resolved.json
```

The mode is set **per receiving core** (`polling`, `interrupt` or `auto`),
because all senders and the receiver of one doorbell must use the same mode.

### When polling, when interrupt

The tool estimates, per receiver and mode:

| Figure | Polling | Interrupt |
| --- | --- | --- |
| Worst-case latency | `period_us + 2 * context_switch_us` | `isr_latency_us + context_switch_us` |
| Interrupt rate | 0 | up to Σ 1/interval of doorbell channels (coalescing lowers it) |
| Backlog per channel | `floor(latency / interval) + 1` elements, compared with `buffer.capacity` |

A mode fits when every channel meets `max_latency_us` with
`latency_margin_percent` headroom (default 20 %), no buffer overflows, and for
interrupt mode: the platform has an inter-core interrupt, the core is
`sgi_capable`, no channel is `pending_source` only, and the rate stays within
`max_rate_hz`. `auto` picks the fitting mode; if both fit, `auto_policy.prefer`
decides (default polling: constant load, no inter-core interrupts).

| Situation | Typical result |
| --- | --- |
| Periodic data, latency requirement several times the polling period | polling |
| Latency requirement below the polling period (plus switches) | interrupt |
| No inter-core interrupt hardware, or producers not calling notify (`pending_source`) | polling |
| Very frequent notifications exceeding the interrupt budget | polling, with a period short enough for the latency |

### Main parameters

| Section | Parameters |
| --- | --- |
| `platform` | `interrupt_mechanism`, `tick_us`, `isr_latency_us`, `context_switch_us`, `priority_order` |
| `shared_memory` | `section`, `owner_core`, `cache_policy`, `alignment` |
| `cores` | `name`, `id`, `sgi_capable` |
| `tasks` | consumer tasks: `name`, `core`, `priority`, `stack_size` |
| `receivers` | `core`, `mode`, `notifier_task`, `polling.period_us`, `interrupt.{line, priority, max_rate_hz}`, `auto_policy` |
| `channels` | `id`, `receiver`, `senders`, `consumer_task`, `detection` (doorbell / pending_source / both), `traffic`, `max_latency_us`, `buffer` |

Checked rules include: cross-core only (a sender may not be the receiving
core), consumer task on the receiving core, unique channel ids per core,
polling period not below the tick, notifier more urgent than its consumers
(warning).

### Samples for the demo

`ipc/config/examples/` mirrors `example/ipc_demo.c` (core 0 receives, core 1
sends, channel 3, ring of 64 × 16 bytes, notifier period 1000 µs, sender pause
100–1499 µs):

| File | Mode | Result |
| --- | --- | --- |
| `ipc_demo_polling.yaml` | polling, doorbell, 5 ms requirement | polling, 1100 µs estimate |
| `ipc_demo_polling_source.yaml` | polling, `ring_has_pending` source | polling, 1100 µs estimate |
| `ipc_demo_interrupt.yaml` | interrupt, 1 ms requirement | interrupt, 750 µs estimate, ≤ 10 kHz |
| `ipc_demo_auto.yaml` | auto, 1 ms requirement | interrupt (polling rejected: 1100 µs + margin > 1 ms) |

The configuration is not yet turned into C code; the demo still sets the same
values in source.

## Use with the OpenBSW middleware

- The notifier task must **never** call `process<Cluster>Cluster()`. The
  middleware asserts that proxies and skeletons are used only from the task
  that initialized them; the notifier only wakes the cluster task, which then
  processes its own queue.
- **Polling without touching the middleware**: bind one channel per cluster
  with a pending source that checks the generated queue, e.g.
  `!Receiver(*middleware::shm::getQueueToCluster0()).isEmpty()`.
- **Interrupt mode** needs `ipc_sender_notify()` right after a successful
  queue write of the cluster connection (the generated `write()` in
  `libs/bsw/middleware/tools/cpp_generator/templates/jinja/macros/cluster_connections.jinja`)
  and a cluster-to-core table. That generator change is not part of this
  directory.
- Request timeouts and cyclic PDU transmission still run in
  `update<Cluster>ClusterTimeouts()`, so keep a periodic timer in the cluster
  task in addition to the event wakeup.

## Build and test on a host

Requires CMake ≥ 3.22, a C99/C++17 GCC or Clang with pthreads.

```sh
cmake -S ipc -B build/ipc -G Ninja
cmake --build build/ipc
ctest --test-dir build/ipc --output-on-failure
build/ipc/ipcDemo all 500        # scenarios: polling | polling-source | interrupt | all
```

The demo checks that every sample arrives once and in order and prints latency
and counters (notifier runs, empty runs, wakeups, interrupts, coalesced rings).
Polling latency on a host depends on the OS sleep resolution; on Windows hosts
it is about 15 ms instead of the configured 1 ms period.

To build inside the OpenBSW tree instead of standalone, add
`add_subdirectory(ipc)` (and `add_subdirectory(ipc/test)` in the unit-test
build) to the root `CMakeLists.txt`; the root build already provides
`gtest_main`.

## Limits

- 32 channels per receiving core (`IPC_MAX_CHANNELS`).
- Requires always-lock-free 32-bit atomics (checked at compile time).
- The doorbell gives no ordering between channels and no payload integrity;
  those are properties of the data structure the channel stands for.

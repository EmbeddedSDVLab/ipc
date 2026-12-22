# ipc: Software Architecture Description

This document describes the software architecture of the `ipc` module as it is
instantiated by the two-core example [`ipc/example/ipc_demo.c`](../example/ipc_demo.c)
and the sample configurations in [`ipc/config/examples`](../config/examples).

Diagrams are Mermaid blocks. GitHub renders them directly; in VS Code use the
Markdown preview with a Mermaid extension (e.g. "Markdown Preview Mermaid
Support").

## Contents

1. [Purpose and scope](#1-purpose-and-scope)
2. [Terms](#2-terms)
3. [Architectural drivers](#3-architectural-drivers)
4. [System context](#4-system-context)
5. [Static view](#5-static-view)
6. [Deployment view](#6-deployment-view)
7. [Dynamic view](#7-dynamic-view)
8. [Concurrency and absence of lost notifications](#8-concurrency-and-absence-of-lost-notifications)
9. [Configuration view](#9-configuration-view)
10. [Timing and resources](#10-timing-and-resources)
11. [Error handling](#11-error-handling)
12. [Design decisions](#12-design-decisions)
13. [Verification](#13-verification)
14. [Traceability](#14-traceability)
15. [Constraints and assumptions of use](#15-constraints-and-assumptions-of-use)

## 1. Purpose and scope

> [!TIP]
> **Target: multi-core MCUs running a POSIX-style RTOS**
>
> 🟢 **Eclipse ThreadX** &nbsp;·&nbsp; 🟢 **Zephyr** &nbsp;·&nbsp; 🟢 **FreeRTOS** &nbsp;·&nbsp; 🟢 **SAFERTOS**
>
> and other RTOSes with POSIX-like primitives (tasks, events or semaphores,
> ISRs), e.g. NuttX.

In scope:

- notification of new data **between cores** through shared memory;
- the two operation modes, polling and inter-core interrupt, and the variant
  "polling with pending source" for producers that do not notify;
- the POSIX simulation platform used to run the example on a host;
- the configuration schema and the mode selection.

Out of scope:

- communication between tasks of the same core (rejected by design);
- transport of the payload itself: the payload stays in an application data
  structure (here a single-producer single-consumer ring);
- payload integrity protection (E2E) and access protection of shared memory;
- code generation from the configuration (the example sets the configured
  values in source).

## 2. Terms

| Term | Meaning |
| --- | --- |
| Channel | Identifier (0 to 31) of one data source on one receiving core. |
| Doorbell | `ipc_doorbell_t`: 32-bit pending-channel mask of one receiving core, placed in shared memory. Multi-producer, single-consumer. |
| Notifier task | Task of the receiving core that runs `ipc_receiver_run()`: it detects pending channels and wakes consumer tasks. It never consumes data. |
| Consumer task | Task of the receiving core that owns and reads the data of a channel. |
| Pending source | Optional callback that tells the notifier whether a data structure holds unread data, without consuming it. |
| SGI | Inter-core interrupt raised by the sending core on the receiving core. Used as a generic name: GIC SGI on Cortex-A/R, mailbox / messaging unit on multi-core Cortex-M, GPSR on AURIX (see [6.1](#61-inter-core-interrupt-on-real-devices)). |
| Owner core | Core that initializes the shared memory before the other cores use it. |
| Latched wakeup | Wakeup that is remembered if the task is not waiting yet (event flag, binary semaphore, task notification). |

## 3. Architectural drivers

The drivers were collected during the design of the module. They are not
formal software requirements; replace them by requirement IDs when a software
requirements specification exists.

| ID | Driver |
| --- | --- |
| D1 | Cross-core only: notifications between tasks of the same core are not supported and must be rejected. |
| D2 | Two operation modes, polling and software generated interrupt, selectable per receiving core, with guidance on which one to use. |
| D3 | No notification may be lost, whatever the interleaving of senders, interrupt and notifier. |
| D4 | Data stays owned by the consumer task. The notifier only wakes it, so data structures that must be accessed from their owning task stay safe. |
| D5 | Portable C99 with no dependency beyond the C standard library and the GCC/Clang `__atomic` builtins (host, Arm and TriCore toolchains). |
| D6 | Bounded interrupt load on the receiving core. |
| D7 | Usable with producers that cannot be changed to notify. |

## 4. System context

Core 1 produces timestamped samples into a ring in shared memory and notifies
channel 3 of core 0. On core 0 the notifier task wakes the consumer task, which
drains the ring, checks the sequence and measures the latency.

```mermaid
flowchart LR
    subgraph core1["Core 1 (sender)"]
        producer["Producer task"]
        sender["ipc sender"]
    end
    subgraph shm["Shared memory"]
        bell["Doorbell of core 0"]
        ring["SPSC ring<br/>ring_to_core0"]
    end
    subgraph core0["Core 0 (receiver)"]
        isr["Inter-core ISR"]
        notifier["Notifier task<br/>(ipc receiver)"]
        consumer["Consumer task"]
    end
    producer -->|push sample| ring
    producer -->|"notify(channel 3)"| sender
    sender -->|"ring (fetch_or)"| bell
    sender -.->|"SGI<br/>(interrupt mode)"| isr
    isr -->|wakeup| notifier
    notifier -->|"take (exchange)"| bell
    notifier -.->|"has_pending<br/>(polling-source)"| ring
    notifier -->|wakeup| consumer
    consumer -->|pop| ring
```

## 5. Static view

### 5.1 Components

```mermaid
flowchart TB
    subgraph core["ipc core library (C99)"]
        ipc_sender
        ipc_receiver
        ipc_doorbell
        ipc_atomic
        ipc_types
    end
    subgraph posix["platform/posix"]
        ipc_posix
    end
    subgraph example["example"]
        ipc_demo
    end
    subgraph configuration["configuration"]
        schema["ipc_config.schema.yaml"]
        tool["ipc_config.py"]
        samples["examples/*.yaml"]
    end
    trigger(("ipc_trigger_fn"))
    wakeup(("ipc_wakeup_fn"))
    pending(("ipc_pending_fn"))

    ipc_sender --> ipc_doorbell
    ipc_receiver --> ipc_doorbell
    ipc_doorbell --> ipc_atomic
    ipc_sender --> ipc_types
    ipc_receiver --> ipc_types

    ipc_sender -.->|"requires<br/>(interrupt mode)"| trigger
    ipc_receiver -.->|requires| wakeup
    ipc_receiver -.->|"requires<br/>(optional)"| pending

    ipc_posix ---|provides| trigger
    ipc_posix ---|provides| wakeup
    ipc_demo ---|provides| pending

    ipc_demo --> ipc_sender
    ipc_demo --> ipc_receiver
    ipc_demo --> ipc_posix

    tool -->|validates with| schema
    tool -->|checks| samples
    samples -.->|mirror constants of| ipc_demo
```

| Component | Files | Responsibility |
| --- | --- | --- |
| ipc_types | `include/ipc/ipc_types.h` | Identifiers, modes, status codes, platform hook types. |
| ipc_atomic | `include/ipc/ipc_atomic.h` | 32-bit atomic operations; compile-time check that they are always lock-free. |
| ipc_doorbell | `include/ipc/ipc_doorbell.h`, `src/ipc_doorbell.c` | Pending mask with ring (`fetch_or`), take (`exchange`) and statistics. |
| ipc_sender | `include/ipc/ipc_sender.h`, `src/ipc_sender.c` | Cross-core check, notification, interrupt trigger on the idle-to-busy transition. |
| ipc_receiver | `include/ipc/ipc_receiver.h`, `src/ipc_receiver.c` | Binding table check, ISR entry, notifier run with wakeup de-duplication. |
| ipc_posix | `platform/posix` | Latched event (task wakeup), simulated interrupt line and controller, monotonic time, sleep. |
| ipc_demo | `example/ipc_demo.c` | Producer, notifier and consumer tasks, SPSC ring, three scenarios, pass criteria. |
| Configuration | `config/schema`, `config/examples`, `tools/ipc_config.py` | Schema, sample configurations, validation and mode selection. |

### 5.2 Provided interface

| Function | Called on / from | Behavior |
| --- | --- | --- |
| `ipc_doorbell_reset` | owner core, startup | Clears bits and statistics before other cores use the doorbell. |
| `ipc_sender_init` | sending core | Stores the configuration; `IPC_E_SAME_CORE` if local and target core are equal, `IPC_E_MISSING_INTERRUPT` in interrupt mode without driver. |
| `ipc_sender_notify`, `ipc_sender_notify_mask` | sending task, after the payload is published | Rings the target doorbell; in interrupt mode triggers the SGI if the doorbell was idle. |
| `ipc_receiver_init` | receiving core | Checks the binding table (channel range, unique channels, tasks set). |
| `ipc_receiver_on_interrupt` | inter-core ISR | Wakes the notifier task (interrupt mode); counted only in polling mode. |
| `ipc_receiver_run` | notifier task | Takes the doorbell, checks the pending sources, wakes each affected task once; returns the pending mask. |
| `ipc_*_get_stats` | any | Copies the counters. |

### 5.3 Required interface

| Hook | Called from | Contract | Example implementation |
| --- | --- | --- | --- |
| `ipc_trigger_fn` | sending task | Raises the inter-core interrupt on the target core; does not block; may be called while it is pending. | `ipc_posix_irq_controller_trigger` |
| `ipc_wakeup_fn` (notifier) | inter-core ISR | ISR safe and latched. | `ipc_posix_event_signal` |
| `ipc_wakeup_fn` (consumer) | notifier task | Latched. | `ipc_posix_event_signal` |
| `ipc_pending_fn` | notifier task | Cheap, does not consume. | `ring_has_pending` |

### 5.4 Shared data

The example places all shared data in `shared_memory_t`:

| Field | Writer | Reader | Access |
| --- | --- | --- | --- |
| `doorbell[0].pending` | core 1 (ring), core 0 (take) | core 0 | `fetch_or` / `exchange`, acquire-release |
| `doorbell[0]` statistics | core 1, core 0 | any | relaxed increments |
| `ring_to_core0.head` | core 1 | core 0 | store release / load acquire |
| `ring_to_core0.tail` | core 0 | core 1 | store release / load acquire |
| `ring_to_core0.items[64]` | core 1 | core 0 | plain, ordered by `head` and `tail` |

`doorbell[1]` is reserved for core 1 as a receiver and stays unused in the
example.

## 6. Deployment view

```mermaid
flowchart LR
    subgraph core1["Core 1 (id 1) - sender"]
        producer["producer task"]
        tx["ipc_sender_t<br/>target core 0"]
        irq["inter-core interrupt driver<br/>(ipc_interrupt_t)"]
    end
    subgraph shm["Shared memory - section .ipc_shared"]
        bell["ipc_doorbell_t doorbell[2]<br/>16 bytes each"]
        ring["spsc_ring_t ring_to_core0<br/>64 x 16 bytes"]
    end
    subgraph core0["Core 0 (id 0) - receiver, owner core"]
        isr["Inter-core ISR<br/>line posix_irq_line_core0<br/>priority 1"]
        notifier["notifier task<br/>priority 3"]
        consumer["consumer task<br/>priority 2"]
        rx["ipc_receiver_t<br/>channel 3 -> consumer"]
    end
    note["POSIX simulation: one process, one thread per task,<br/>one thread per interrupt line; the shared memory is<br/>a calloc'ed shared_memory_t."]

    producer --> tx
    tx --> irq
    tx --> bell
    producer --> ring
    irq -.->|SGI| isr
    isr --> rx
    notifier --> rx
    rx --> bell
    consumer --> ring
    shm ~~~ note
    style note fill:#fff8dc,stroke:#c8b560
```

| Element | Core | Notes |
| --- | --- | --- |
| producer task | core 1 | Pauses 100 to 1499 us between samples (sporadic traffic). |
| notifier task | core 0 | Priority 3, above the consumer. Polling period 1000 us in polling mode. |
| consumer task | core 0 | Priority 2. Owns `ring_to_core0`. |
| inter-core ISR | core 0 | Interrupt mode only; calls `ipc_receiver_on_interrupt`. |
| shared memory | both | Section `.ipc_shared`; owner core 0. Doorbell 16 bytes, ring 64 x 16 bytes plus indexes. |

On the POSIX platform every task and every interrupt line is a thread of one
process, and `shared_memory_t` is allocated with `calloc`. Task priorities are
recorded in the configuration but not applied by the simulation.

### 6.1 Inter-core interrupt on real devices

On a device the simulated interrupt line is replaced by the inter-core
interrupt of the hardware, behind the required interface `ipc_trigger_fn`
(section [5.3](#53-required-interface)). The core library stays unchanged.

| Architecture | Inter-core interrupt | Examples | `interrupt_mechanism` |
| --- | --- | --- | --- |
| Cortex-A / Cortex-R with GIC | **SGI** (software generated interrupt) | Cortex-R52, Cortex-R5F, Cortex-A53 | `gic_sgi` |
| **Multi-core Cortex-M** | **Mailbox / messaging unit / IPC peripheral** (each core has its own NVIC, Cortex-M has no SGI) | NXP i.MX RT1170 MU, STM32H7/MP1 IPCC or HSEM, nRF5340 IPC, PSoC 6 IPC, RP2040 SIO FIFO | `messaging_unit`, `hw_semaphore` |
| AURIX TriCore | **GPSR** (general purpose service request) | TC3xx, TC4xx | `aurix_gpsr` |
| Host simulation | interrupt line thread | `platform/posix` | `posix_simulation` |

Notes for mailbox-based devices (multi-core Cortex-M):

- **The mailbox is only a signal.** Which channels have news is already in the
  doorbell in shared memory, so the mailbox payload does not matter: write any
  value (e.g. `0`) just to raise the interrupt.
- **The mailbox FIFO cannot overflow.** `ipc` triggers only on the
  idle-to-busy transition of the doorbell, so at most one trigger per receiving
  core is outstanding.
- **In the ISR, read or clear the mailbox first**, then call
  `ipc_receiver_on_interrupt()`; otherwise the interrupt fires again and again.
- **`SEV`/`WFE` is not a replacement.** `SEV` only wakes a core sleeping in
  `WFE`; it does not run an ISR.

## 7. Dynamic view

### 7.1 Startup

```mermaid
sequenceDiagram
    participant main as main<br/>(owner core 0)
    participant shm as Shared memory
    participant c0 as Core 0 setup
    participant c1 as Core 1 setup
    participant tasks as Tasks

    main->>shm: ipc_doorbell_reset(doorbell[0..1])
    main->>c0: ipc_posix_event_init(notifier, consumer)
    c0->>c0: ipc_receiver_init(core 0, doorbell[0],<br/>mode, notifier, bindings {ch 3 -> consumer})
    opt interrupt mode
        c0->>c0: ipc_posix_irq_line_start(line core 0,<br/>ISR = ipc_receiver_on_interrupt)
    end
    main->>c1: ipc_posix_irq_controller_attach(core 0, line)
    c1->>c1: ipc_sender_init(core 1 -> core 0,<br/>doorbell[0], mode, driver)
    Note right of c1: Fails with IPC_E_SAME_CORE if both cores<br/>are equal (cross-core only).
    main->>tasks: start consumer, notifier, producer
```

Core 0 owns the shared memory and resets the doorbells before any task starts.
On a target, the other cores must wait for a startup barrier before they access
it.

### 7.2 Polling with doorbell

```mermaid
sequenceDiagram
    participant P as Producer task<br/>(core 1)
    participant S as ipc_sender
    participant M as Shared memory<br/>ring + doorbell
    participant N as Notifier task<br/>(core 0)
    participant C as Consumer task<br/>(core 0)

    P->>M: ring_push(sample)<br/>store head (release)
    P->>S: ipc_sender_notify(channel 3)
    S->>M: ipc_doorbell_ring(bit 3)<br/>fetch_or (acq_rel)
    Note right of S: polling mode: no interrupt

    loop every polling.period_us (1000 us)
        N->>M: ipc_receiver_run()<br/>ipc_doorbell_take(): exchange(0)
        alt bits pending
            N->>C: wakeup(consumer)
            C->>M: ring_pop() until empty
        else nothing pending
            N->>N: empty run counted
        end
    end
```

The worst-case latency is one polling period plus scheduling of the notifier and
of the consumer.

### 7.3 Polling with pending source

```mermaid
sequenceDiagram
    participant P as Producer task<br/>(core 1)
    participant M as Shared memory<br/>ring
    participant N as Notifier task<br/>(core 0)
    participant C as Consumer task<br/>(core 0)

    P->>M: ring_push(sample)
    Note right of P: No ipc_sender_notify(): the producer is<br/>unchanged (like an existing queue that cannot be modified).

    loop every polling.period_us (1000 us)
        N->>M: ipc_receiver_run()<br/>ring_has_pending(): head != tail
        alt data pending
            N->>C: wakeup(consumer)
            C->>M: ring_pop() until empty
        else empty
            N->>N: empty run counted
        end
    end
```

The producer is unchanged; the notifier asks the ring directly. This variant can
only be used in polling mode, because nothing raises an interrupt (driver D7).

### 7.4 Interrupt

```mermaid
sequenceDiagram
    participant P as Producer task<br/>(core 1)
    participant S as ipc_sender
    participant M as Shared memory<br/>ring + doorbell
    participant I as Inter-core ISR<br/>(core 0)
    participant N as Notifier task<br/>(core 0)
    participant C as Consumer task<br/>(core 0)

    P->>M: ring_push(sample)<br/>store head (release)
    P->>S: ipc_sender_notify(channel 3)
    S->>M: ipc_doorbell_ring(bit 3)<br/>fetch_or (acq_rel)
    alt doorbell was idle (previous == 0)
        S->>I: trigger(core 0): SGI
        I->>N: ipc_receiver_on_interrupt()<br/>wakeup(notifier) [latched]
    else doorbell busy (previous != 0)
        S->>S: no SGI (coalesced),<br/>the pending take covers it
    end

    N->>M: ipc_receiver_run()<br/>ipc_doorbell_take(): exchange(0) -> bit 3
    N->>C: wakeup(consumer) [latched]
    C->>M: ring_pop() until empty
```

Only the idle-to-busy transition of the doorbell raises an interrupt. Later
notifications before the take are coalesced; the take returns all their bits.
The interrupt rate is therefore at most the notification rate and usually lower
(driver D6).

### 7.5 Doorbell states

```mermaid
stateDiagram-v2
    state "Idle<br/>pending == 0" as Idle
    state "Busy<br/>pending != 0" as Busy

    [*] --> Idle: ipc_doorbell_reset() (owner core)
    Idle --> Busy: ring(bits) returns true, sender raises SGI (interrupt mode)
    Busy --> Busy: ring(bits) returns false, coalesced
    Busy --> Idle: take() returns pending bits
    Idle --> Idle: take() returns 0 (empty run)
```

### 7.6 Shutdown

The example joins the producer, then the consumer once it received every sample,
sets the stop flag, joins the notifier and finally stops the interrupt line.

## 8. Concurrency and absence of lost notifications

The design meets driver D3 by the following rules:

1. The producer publishes the payload (release store of `head`) before it rings
   the doorbell. `ring` and `take` are acquire-release, so a consumer woken
   through a take sees the payload.
2. Every wakeup is latched. A wakeup issued while the notifier or the consumer
   is still running makes its next wait return immediately.
3. The consumer drains its ring completely after each wakeup.
4. In interrupt mode the sender triggers the SGI when `ring` finds the doorbell
   idle. If the notifier takes the doorbell between two rings, the second ring
   finds it idle again and triggers a new SGI.

Cases:

- **Notification while the notifier runs**: the bit is either taken by the
  running `take` or stays set; in the second case the doorbell is busy and, in
  interrupt mode, a new SGI was raised when it became busy again after the take.
- **Data arriving while the consumer drains**: either the drain loop pops it, or
  the matching notification wakes the consumer again.
- **Several channels of one task pending**: the task is woken once and drains
  all its sources.

The stress test drives three sender threads with 20000 notifications each
against one receiver in both modes; a lost notification would leave the consumer
waiting and fail the test on timeout.

## 9. Configuration view

Each receiving core has one doorbell, so the operation mode is configured per
receiving core: all senders and the receiver of one doorbell use the same mode.
The configuration is validated against
[`config/schema/ipc_config.schema.yaml`](../config/schema/ipc_config.schema.yaml)
and checked by [`tools/ipc_config.py`](../tools/ipc_config.py), which also
resolves `mode: auto`.

```mermaid
flowchart TD
    start(["start"]) --> read["Read receiver and the channels of its core"]
    read --> mode{"mode"}
    mode -->|polling or interrupt| assess["Assess the configured mode"]
    assess --> fit{"all channels fit?"}
    fit -->|yes| use["Use the configured mode"]
    fit -->|no| err1["Error<br/>(interrupt rate over budget: warning only)"]
    mode -->|auto| ap["Assess polling:<br/>tick, latency + margin, buffers"]
    ap --> ai["Assess interrupt:<br/>hardware, sgi_capable core, doorbell channels,<br/>latency + margin, buffers, max_rate_hz"]
    ai --> both{"both fit?"}
    both -->|yes| prefer["Use auto_policy.prefer<br/>(default polling)"]
    both -->|no| one{"one fits?"}
    one -->|yes| usefit["Use the fitting mode"]
    one -->|none| err2["Error: no mode satisfies the requirements"]
    use --> stop(["stop"])
    err1 --> stop
    prefer --> stop
    usefit --> stop
    err2 --> stop
```

Estimates used by the selection:

| Figure | Formula |
| --- | --- |
| Polling latency | `polling.period_us + 2 * context_switch_us` |
| Interrupt latency | `isr_latency_us + context_switch_us` |
| Interrupt rate | Sum of `1 / interval` over channels using the doorbell (upper bound). |
| Backlog | `floor(latency / interval) + 1` elements, at least `burst_size`, compared with `buffer.capacity` (not checked for data units). |

A mode fits when every channel meets `max_latency_us` with
`latency_margin_percent` headroom and no buffer overflows. Interrupt mode also
needs an inter-core interrupt on the platform, an `sgi_capable` receiving core,
only doorbell channels and a rate within `max_rate_hz`.

Mapping of the example to its configurations:

| Configuration item | Value | Source in `ipc_demo.c` |
| --- | --- | --- |
| receiving / sending core | `core0` (id 0) / `core1` (id 1) | `CORE_RECEIVER`, `CORE_SENDER` |
| channel id | 3 | `CHANNEL_SAMPLES` |
| `buffer` | ring, capacity 64, element 16 bytes | `RING_SIZE`, `sizeof(sample_t)` |
| `polling.period_us` | 1000 | `NOTIFIER_PERIOD_US` |
| `traffic.min_interarrival_us` | 100 (sporadic) | `100 + rand % 1400` |
| `pending_source.function` | `ring_has_pending` | `ring_has_pending()` |

Sample configurations:

| File | Case | Result of `ipc_config.py` |
| --- | --- | --- |
| `ipc_demo_polling.yaml` | polling, doorbell, 5 ms requirement | polling, 1100 us estimated, backlog 12 / 64 |
| `ipc_demo_polling_source.yaml` | polling, pending source, 5 ms | polling, 1100 us estimated |
| `ipc_demo_interrupt.yaml` | interrupt, doorbell, 1 ms | interrupt, 750 us estimated, rate up to 10 kHz of 20 kHz budget |
| `ipc_demo_auto.yaml` | auto, 1 ms | interrupt; polling rejected (1100 us plus 20 % margin above 1 ms) |

The platform figures of the samples (tick 1000 us, `isr_latency_us` 700,
`context_switch_us` 50) are assumptions for a host-like platform; they must be
measured on the target.

## 10. Timing and resources

Memory: one `ipc_doorbell_t` (16 bytes) per receiving core in shared memory.
Sender and receiver objects live in core-local memory; the binding table is
constant. The core library allocates no memory and has no unbounded loop:
`ipc_receiver_run` is linear in the number of bindings (at most 32).

Results of `ipcDemo all 500` (Windows 11 host, MSYS2 GCC 16.2, Debug build,
POSIX threads simulation):

| Scenario | Latency p50 | Latency p99 | Counters |
| --- | --- | --- | --- |
| polling | 57 us | 16564 us | 502 runs, 106 empty, 104 rings coalesced |
| polling-source | 91 us | 16999 us | 504 runs, 143 empty |
| interrupt | 88 us | 635 us | 500 interrupts, 0 empty runs |

All three scenarios received 500 of 500 samples in order. The polling p99 is
dominated by the host sleep resolution (about 15.6 ms on Windows instead of the
configured 1 ms); on an RTOS with a 1 ms tick the polling latency follows the
configured period. Host figures are not representative of a target.

## 11. Error handling

| Situation | Behavior |
| --- | --- |
| Sender with equal local and target core | `ipc_sender_init` returns `IPC_E_SAME_CORE`; every later notify is rejected with the same code and counted. |
| Interrupt mode without driver | `IPC_E_MISSING_INTERRUPT`, sender rejects notifications. |
| Channel out of range or empty mask | `IPC_E_INVALID_CHANNEL`, counted as rejected, doorbell unchanged. |
| Invalid binding table | `ipc_receiver_init` returns `IPC_E_INVALID_BINDING` or `IPC_E_INVALID_CHANNEL`; `ipc_receiver_run` then does nothing and leaves the doorbell untouched. |
| Interrupt received in polling mode | Counted as `unexpected_interrupts`; no wakeup. |
| Bit of a channel without binding | Taken and returned by `ipc_receiver_run`; nobody is woken. |
| Ring full (example) | The producer retries after 50 us and counts `full_retries`. |

## 12. Design decisions

| ID | Decision | Rationale |
| --- | --- | --- |
| DD1 | One doorbell bitmask per receiving core instead of one flag per channel. | One atomic operation per notify and per take; the take tells which channels are pending without scanning. |
| DD2 | Trigger the SGI only on the idle-to-busy transition. | Bounds the interrupt load (D6) without losing notifications (D3). |
| DD3 | The notifier only wakes, the consumer reads. | Keeps data ownership and task affinity (D4); the notifier stays short. |
| DD4 | Mode per receiving core. | Senders and receiver share one doorbell; a mixed mode would leave notifications unseen. |
| DD5 | Platform hooks as function pointer plus context. | Same core library on POSIX, FreeRTOS, ThreadX and bare-metal (D5). |
| DD6 | `__atomic` builtins with a compile-time lock-free check. | Works in C99 on the targeted toolchains; a lock-based fallback would not work across cores. |
| DD7 | Optional pending sources next to the doorbell. | Allows producers that cannot notify (D7), e.g. an existing queue that cannot be modified. |
| DD8 | Reject same-core use at initialization. | Enforces the cross-core scope (D1) early and visibly. |

## 13. Verification

| Test | Content |
| --- | --- |
| `DoorbellTest` | Idle transition, coalescing, take and clear, reset, invalid input. |
| `SenderTest` | Same core rejected, interrupt driver required, polling never triggers, interrupt triggers once per idle transition, invalid channels. |
| `ReceiverTest` | Wakeup mapping, de-duplication, pending source, empty runs, interrupt handling per mode, invalid bindings. |
| `CrossCoreStressTest` | Three senders, 20000 notifications each, both modes, no lost notification; interrupts equal idle transitions. Repeated 300 times without failure. |
| `ipcDemo` | End to end: all samples received once and in order, no timeout, no rejected notification. |
| `ipcConfigTool`, `ipcConfigExamples` | Schema and rule checks, mode selection, sample configurations valid with the documented result. |

## 14. Traceability

| Driver | Design elements | Verification |
| --- | --- | --- |
| D1 | DD8, `ipc_sender_init`, configuration rule "sender is not the receiver" | `SenderTest.SameCoreIsRejected`, `ReferenceTest` |
| D2 | DD4, `ipc_mode_t`, configuration `mode` and mode selection | `CrossCoreStressTest` (both modes), `ModeResolutionTest`, `ipcDemo` |
| D3 | DD2, latched wakeups, concurrency rules | `CrossCoreStressTest`, `ipcDemo` |
| D4 | DD3, `ipc_receiver_run` | `ReceiverTest.InterruptWakesNotifierInInterruptMode` |
| D5 | DD5, DD6, `ipc_atomic.h` | Build with `-std=c99 -Wall -Wextra -Wpedantic -Werror` |
| D6 | DD2, `max_rate_hz` check | `SenderTest.InterruptModeTriggersOnlyOnIdleTransition`, rate rule tests |
| D7 | DD7, `ipc_pending_source_t` | `ReceiverTest.PendingSourceIsCheckedWithoutDoorbell`, scenario polling-source |

## 15. Constraints and assumptions of use

- At most 32 channels per receiving core.
- Shared memory is coherent for all participating cores (non-cached section or
  coherent caches) and initialized by the owner core before use.
- 32-bit atomics are always lock-free on the target (checked at compile time).
- Wakeup hooks latch; the notifier wakeup is ISR safe.
- The inter-core ISR acknowledges the interrupt before calling
  `ipc_receiver_on_interrupt`.
- The notifier task does not consume data and is more urgent than its
  consumers.
- Ordering and integrity of the payload are properties of the application data
  structure, not of `ipc`.
- The latency and rate figures of the configuration are estimates; measure them
  on the target.

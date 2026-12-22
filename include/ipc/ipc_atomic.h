/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 Embedded SDV Lab */

/**
 * \file
 * Minimal 32-bit atomic operations used by the ipc layer.
 *
 * The ipc data structures live in memory shared by several cores. They need
 * lock-free atomics: a lock-based fallback would use a lock that is private to
 * one core or process. The GCC/Clang __atomic builtins are used because they
 * are available in C99 mode on host compilers and on embedded GCC/Clang based
 * toolchains (arm-none-eabi, TriCore...). Port this file for other compilers.
 */
#ifndef IPC_ATOMIC_H
#define IPC_ATOMIC_H

#include <stdint.h>

#if !defined(__GNUC__) && !defined(__clang__)
#error "ipc_atomic.h: port the atomic operations to this compiler"
#endif

/* 32-bit atomics must always be lock-free (value 2) to work across cores. */
#if !defined(__GCC_ATOMIC_INT_LOCK_FREE) || (__GCC_ATOMIC_INT_LOCK_FREE != 2)
#error "ipc_atomic.h: 32-bit atomics are not always lock-free on this target"
#endif

#ifdef __cplusplus
extern "C"
{
#endif

static inline uint32_t ipc_atomic_load_acquire(uint32_t const* p)
{ return __atomic_load_n(p, __ATOMIC_ACQUIRE); }

static inline uint32_t ipc_atomic_load_relaxed(uint32_t const* p)
{ return __atomic_load_n(p, __ATOMIC_RELAXED); }

static inline void ipc_atomic_store_release(uint32_t* p, uint32_t v)
{ __atomic_store_n(p, v, __ATOMIC_RELEASE); }

static inline void ipc_atomic_store_relaxed(uint32_t* p, uint32_t v)
{ __atomic_store_n(p, v, __ATOMIC_RELAXED); }

/** Returns the previous value. */
static inline uint32_t ipc_atomic_fetch_or_acq_rel(uint32_t* p, uint32_t v)
{ return __atomic_fetch_or(p, v, __ATOMIC_ACQ_REL); }

/** Returns the previous value. */
static inline uint32_t ipc_atomic_exchange_acq_rel(uint32_t* p, uint32_t v)
{ return __atomic_exchange_n(p, v, __ATOMIC_ACQ_REL); }

static inline void ipc_atomic_inc_relaxed(uint32_t* p)
{ (void)__atomic_fetch_add(p, 1U, __ATOMIC_RELAXED); }

#ifdef __cplusplus
}
#endif

#endif /* IPC_ATOMIC_H */

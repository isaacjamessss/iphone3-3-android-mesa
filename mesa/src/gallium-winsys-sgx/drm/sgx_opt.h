/*
 * Copyright © 2026 Joseph Telaak
 * SPDX-License-Identifier: MIT
 *
 * Cached debug options for the hot paths (perf 2026-12-14).
 *
 * The bring-up knobs (SGX535_*, SGX_DUMP_*, ...) were looked up with
 * debug_get_*_option() / getenv() at every use: ~15-25 lookups per draw on
 * the SGX535 paths. On Android os_get_option() is getenv() and then, for an
 * unset name, three __system_property_get() calls (debug.mesa.x, vendor.
 * mesa.x, mesa.x) after lower-casing the name: each lookup a trie walk of
 * the property area, every draw.
 *
 * SGX_OPT_* look each name up once per call site, the first time it runs,
 * and keep the string. SGX_PERF_OPTCACHE=0 (setprop debug.mesa.sgx.perf.
 * optcache 0) looks up at every use again, as before, so a knob can be
 * changed while a process runs.
 */
#ifndef SGX_OPT_H
#define SGX_OPT_H

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "util/os_misc.h"
#include "util/u_debug.h"

/* "looked up: not set" */
__attribute__((unused)) static const char sgx_opt_unset_[1];

/* SGX_PERF_OPTCACHE: 1 (default) cache, 0 look up every time */
static inline bool
sgx_perf_optcache(void)
{
   static int on = -1;
   int v = __atomic_load_n(&on, __ATOMIC_RELAXED);

   if (v < 0) {
      v = debug_parse_bool_option(os_get_option("SGX_PERF_OPTCACHE"), true);
      __atomic_store_n(&on, v, __ATOMIC_RELAXED);
   }
   return v;
}

/* the option's string (NULL: unset), from *slot once looked up; env: the
 * environment only (the getenv() call sites), else os_get_option() */
static inline const char *
sgx_opt_lookup_(const char **slot, const char *name, bool env)
{
   const char *v;

   if (!sgx_perf_optcache())
      return env ? getenv(name) : os_get_option(name);
   /* (relaxed: the string is reached through the pointer, an address
    * dependency, which orders the reads on ARM; an acquire load is a dmb
    * at every use, which on the Cortex-A8 waits for the write buffer, full
    * of write-combined ring stores) */
   v = __atomic_load_n(slot, __ATOMIC_RELAXED);
   if (!v) {
      const char *s = env ? getenv(name) : os_get_option(name);

      /* (a copy: Android's value is a thread's buffer, reused) */
      v = s ? strdup(s) : NULL;
      if (!v)
         v = sgx_opt_unset_;
      __atomic_store_n(slot, v, __ATOMIC_RELEASE);
   }
   return v == sgx_opt_unset_ ? NULL : v;
}

/* one slot per call site */
#define SGX_OPT_STR_(name, env)                                                \
   __extension__({                                                             \
      static const char *sgx_opt_slot_;                                        \
      sgx_opt_lookup_(&sgx_opt_slot_, (name), (env));                          \
   })

/* os_get_option(name), cached */
#define SGX_OPT_STR(name) SGX_OPT_STR_(name, false)
/* getenv(name), cached */
#define SGX_ENV(name) SGX_OPT_STR_(name, true)
/* debug_get_num_option / debug_get_bool_option, cached (the default is
 * applied at each use: it may differ from use to use) */
#define SGX_OPT_NUM(name, dflt) debug_parse_num_option(SGX_OPT_STR(name), (dflt))
#define SGX_OPT_BOOL(name, dflt)                                               \
   debug_parse_bool_option(SGX_OPT_STR(name), (dflt))

/*
 * The other perf switches (SGX_PERF_<NAME>, Android debug.mesa.sgx.perf.
 * <name>), read once per process.
 */
#define SGX_PERF_SWITCH(name, dflt)                                            \
   __extension__({                                                             \
      static int sgx_perf_v_ = -1;                                             \
      int v_ = __atomic_load_n(&sgx_perf_v_, __ATOMIC_RELAXED);                \
      if (v_ < 0) {                                                            \
         v_ = debug_parse_bool_option(os_get_option(name), (dflt));            \
         __atomic_store_n(&sgx_perf_v_, v_, __ATOMIC_RELAXED);                 \
      }                                                                        \
      (bool)v_;                                                                \
   })

#endif

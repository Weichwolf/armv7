// SPDX-License-Identifier: GPL-3.0-only
// Freestanding test port. The clock, seed and diagnostic UART are supplied
// by the benchmark harness. No emulated clock enters a host timing result.
#include "coremark.h"

#include <stdarg.h>

#define REGISTER(address) (*(volatile ee_u32 *)(address))
volatile ee_s32 seed1_volatile, seed2_volatile, seed3_volatile = 0x66, seed4_volatile,
                                                seed5_volatile;
ee_u32 default_num_contexts = 1;
static CORE_TICKS start, elapsed;

void portable_init(core_portable *p, int *argc, char *argv[]) {
  (void)argc;
  (void)argv;
  seed1_volatile = seed2_volatile = (ee_s32)REGISTER(0x40000004);
  seed4_volatile = (ee_s32)REGISTER(0x40000008);
  p->portable_id = 1;
}

void portable_fini(core_portable *p) {
  p->portable_id = 0;
}

void start_time(void) {
  start = REGISTER(0x40000000);
}

void stop_time(void) {
  elapsed = REGISTER(0x40000000) - start;
}

CORE_TICKS get_time(void) {
  return elapsed;
}

secs_ret time_in_secs(CORE_TICKS ticks) {
  return ticks / 1000;
}

static void emit(char c) {
  REGISTER(0x4000000c) = (ee_u32)c;
}

static void print_number(unsigned value, unsigned radix, unsigned count) {
  char digits[16];
  unsigned n = 0;
  do {
    digits[n++] = "0123456789abcdef"[value % radix];
    value /= radix;
  } while (value);
  while (count > n) {
    emit('0');
    --count;
  }
  while (n) { emit(digits[--n]); }
}

int ee_printf(const char *fmt, ...) {
  va_list args;
  va_start(args, fmt);
  for (; *fmt; ++fmt) {
    if (*fmt != '%') {
      emit(*fmt);
      continue;
    }
    ++fmt;
    unsigned width = 0;
    while (*fmt >= '0' && *fmt <= '9') { width = width * 10 + *fmt++ - '0'; }
    int wide = *fmt == 'l';
    if (wide) { ++fmt; }
    if (*fmt == 's') {
      const char *s = va_arg(args, const char *);
      while (*s) { emit(*s++); }
    } else if (*fmt == '%') {
      emit('%');
    } else {
      unsigned v = wide ? (unsigned)va_arg(args, unsigned long) : va_arg(args, unsigned);
      if (*fmt == 'd' && (int)v < 0) {
        emit('-');
        v = 0 - v;
      }
      print_number(v, *fmt == 'x' ? 16 : 10, width);
    }
  }
  va_end(args);
  return 0;
}

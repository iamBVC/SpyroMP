/* src/native/host/crash.c — what the log says when the game crashes: the
 * exception and the code addresses that led to it, as offsets in spyro.exe
 * (a linker map, LINK=/MAP, turns them into function names). */

#include <stdio.h>
#include <stdlib.h>

#include "crash.h"
#include "wasm-rt.h"

#ifdef _WIN32
#include <windows.h>

#define MAX_FRAMES 24

/* The code addresses from CTX up, on the line being printed. */
static void print_stack(CONTEXT ctx) {
  char *base = (char *)GetModuleHandleW(NULL);
  int k;

  for (k = 0; k < MAX_FRAMES && ctx.Rip != 0; k++) {
    DWORD64 image, frame;
    void *data;
    RUNTIME_FUNCTION *fn = RtlLookupFunctionEntry(ctx.Rip, &image, NULL);

    if (ctx.Rip >= (DWORD64)base) {
      printf(" +0x%llx", (unsigned long long)(ctx.Rip - (DWORD64)base));
    } else {
      printf(" ?");
    }
    if (fn == NULL) {
      break;
    }
    RtlVirtualUnwind(UNW_FLAG_NHANDLER, image, ctx.Rip, fn, &ctx, &data, &frame,
                     NULL);
  }
  printf("\n");
}

static LONG CALLBACK on_exception(EXCEPTION_POINTERS *info) {
  static volatile LONG done;
  DWORD code = info->ExceptionRecord->ExceptionCode;

  if ((code != EXCEPTION_ACCESS_VIOLATION && code != EXCEPTION_STACK_OVERFLOW &&
       code != EXCEPTION_ILLEGAL_INSTRUCTION &&
       code != EXCEPTION_INT_DIVIDE_BY_ZERO) ||
      InterlockedExchange(&done, 1)) {
    return EXCEPTION_CONTINUE_SEARCH;
  }
  printf("native: crash: exception 0x%08lx at", code);
  if (code == EXCEPTION_STACK_OVERFLOW) {
    printf(" +0x%llx\n",
           (unsigned long long)(info->ContextRecord->Rip -
                                (DWORD64)GetModuleHandleW(NULL)));
    return EXCEPTION_CONTINUE_SEARCH; /* no room to walk it */
  }
  print_stack(*info->ContextRecord);
  return EXCEPTION_CONTINUE_SEARCH;
}

void crash_log_init(void) { AddVectoredExceptionHandler(1, on_exception); }
#else
void crash_log_init(void) {}
#endif

/* A trap in the game's code (WASM_RT_TRAP_HANDLER, CMakeLists.txt): a bad
   address, a division by zero, an indirect call to the wrong function. */
void native_trap(wasm_rt_trap_t code) {
  printf("native: crash: %s at", wasm_rt_strerror(code));
#ifdef _WIN32
  {
    CONTEXT ctx;

    RtlCaptureContext(&ctx);
    print_stack(ctx);
  }
#else
  printf(" ?\n");
#endif
  exit(3);
}

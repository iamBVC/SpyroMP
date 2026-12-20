/* src/native/host/psx_memory.c — see psx_memory.h. */

#define _GNU_SOURCE /* memfd_create */

#include "psx_memory.h"

#include <stdio.h>

#if defined(__APPLE__)
#include <mach/mach.h>
#include <mach/mach_vm.h>
#elif defined(__linux__)
#include <errno.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#elif defined(_WIN32)
#include <windows.h>
#else
#error "psx_memory: no KUSEG mirror for this OS"
#endif

#define WASM_PAGE 0x10000u

/* KUSEG mirror: the game stores some RAM addresses with bit 31 clear
   (collision model pointers, RelocateActorMeshHeader) and dereferences them
   through the mirror. Both linear-memory offsets 0 and PSX_RAM_BASE must name
   the same bytes. Runs before the module is instantiated, while the memory is
   still all zero. */
#if !defined(_WIN32)
static int map_kuseg_mirror(uint8_t *data) {
#if defined(__APPLE__)
  /* Remap the KSEG0 pages over offset 0. */
  mach_vm_address_t mirror = (mach_vm_address_t)(uintptr_t)data;
  vm_prot_t cur, max;
  kern_return_t kr;

  kr = mach_vm_remap(mach_task_self(), &mirror, PSX_RAM_SIZE, 0,
                     VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE, mach_task_self(),
                     (mach_vm_address_t)(uintptr_t)(data + PSX_RAM_BASE), FALSE,
                     &cur, &max, VM_INHERIT_SHARE);
  if (kr != KERN_SUCCESS) {
    fprintf(stderr, "psx_memory: KUSEG mirror remap failed: %s\n",
            mach_error_string(kr));
    return -1;
  }
  return 0;
#else
  /* Private anonymous pages cannot be aliased on Linux: back both views with
     one shared memory file mapped over each. */
  static const uint32_t views[] = {0, PSX_RAM_BASE};
  int fd = memfd_create("psx_ram", MFD_CLOEXEC);
  unsigned i;

  if (fd < 0 || ftruncate(fd, PSX_RAM_SIZE) != 0) {
    fprintf(stderr, "psx_memory: KUSEG mirror memfd failed: %s\n",
            strerror(errno));
    return -1;
  }
  for (i = 0; i < sizeof(views) / sizeof(views[0]); i++) {
    if (mmap(data + views[i], PSX_RAM_SIZE, PROT_READ | PROT_WRITE,
             MAP_SHARED | MAP_FIXED, fd, 0) == MAP_FAILED) {
      fprintf(stderr, "psx_memory: KUSEG mirror map failed: %s\n",
              strerror(errno));
      close(fd);
      return -1;
    }
  }
  close(fd); /* the mappings keep the file alive */
  return 0;
#endif
}

#endif /* !_WIN32 */

#if defined(_WIN32)
/* Windows cannot map a section view over memory that VirtualAlloc already
   reserved (MapViewOfFileEx fails with ERROR_INVALID_ADDRESS), so the linear
   memory is built here instead of by wasm_rt_allocate_memory: one placeholder
   reservation, split into four pieces, the two RAM views replacing their
   placeholders (MapViewOfFile3) and the rest committed as private pages.
   VirtualAlloc2/MapViewOfFile3 (Windows 10 1803+) are looked up at run time
   so no extra import library is needed. */
#ifndef MEM_RESERVE_PLACEHOLDER
#define MEM_RESERVE_PLACEHOLDER 0x00040000
#endif
#ifndef MEM_REPLACE_PLACEHOLDER
#define MEM_REPLACE_PLACEHOLDER 0x00004000
#endif
#ifndef MEM_PRESERVE_PLACEHOLDER
#define MEM_PRESERVE_PLACEHOLDER 0x00000002
#endif

typedef PVOID(WINAPI *virtual_alloc2_fn)(HANDLE, PVOID, SIZE_T, ULONG, ULONG,
                                         void *, ULONG);
typedef PVOID(WINAPI *map_view3_fn)(HANDLE, HANDLE, PVOID, ULONG64, SIZE_T,
                                    ULONG, ULONG, void *, ULONG);

/* [0] KUSEG view, [1] private gap, [2] KSEG0 view, [3] private tail. */
static uint8_t *win_piece[4];

static int win_fail(const char *what) {
  fprintf(stderr, "psx_memory: %s failed: %lu\n", what, GetLastError());
  return -1;
}

static int win_allocate(wasm_rt_memory_t *mem) {
  const SIZE_T total = (SIZE_T)PSX_RAM_BASE + PSX_RAM_RESERVE;
  HMODULE kb = GetModuleHandleW(L"kernelbase.dll");
  virtual_alloc2_fn va2;
  map_view3_fn mv3;
  HANDLE proc = GetCurrentProcess(), section;
  uint8_t *base;
  unsigned i;

  if (kb == NULL) {
    kb = LoadLibraryW(L"kernelbase.dll");
  }
  va2 = kb ? (virtual_alloc2_fn)(void *)GetProcAddress(kb, "VirtualAlloc2")
           : NULL;
  mv3 = kb ? (map_view3_fn)(void *)GetProcAddress(kb, "MapViewOfFile3") : NULL;
  if (va2 == NULL || mv3 == NULL) {
    fprintf(stderr, "psx_memory: needs Windows 10 1803 or later "
                    "(VirtualAlloc2/MapViewOfFile3)\n");
    return -1;
  }

  base = va2(proc, NULL, total, MEM_RESERVE | MEM_RESERVE_PLACEHOLDER,
             PAGE_NOACCESS, NULL, 0);
  if (base == NULL) {
    return win_fail("placeholder reserve");
  }
  win_piece[0] = base;
  win_piece[1] = base + PSX_RAM_SIZE;
  win_piece[2] = base + PSX_RAM_BASE;
  win_piece[3] = base + PSX_RAM_BASE + PSX_RAM_SIZE;
  /* Split the placeholder: [0,RAM) | [RAM,BASE) | [BASE,BASE+RAM) | tail. */
  if (!VirtualFree(win_piece[0], PSX_RAM_SIZE,
                   MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER) ||
      !VirtualFree(win_piece[2], PSX_RAM_SIZE,
                   MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER)) {
    return win_fail("placeholder split");
  }

  section = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0,
                               (DWORD)PSX_RAM_SIZE, NULL);
  if (section == NULL) {
    return win_fail("KUSEG mirror section");
  }
  for (i = 0; i < 4; i += 2) {
    if (mv3(section, proc, win_piece[i], 0, PSX_RAM_SIZE,
            MEM_REPLACE_PLACEHOLDER, PAGE_READWRITE, NULL, 0) == NULL) {
      CloseHandle(section);
      return win_fail("KUSEG mirror view");
    }
  }
  CloseHandle(section); /* the views keep the section alive */

  if (va2(proc, win_piece[1], PSX_RAM_BASE - PSX_RAM_SIZE,
          MEM_RESERVE | MEM_COMMIT | MEM_REPLACE_PLACEHOLDER, PAGE_READWRITE,
          NULL, 0) == NULL ||
      va2(proc, win_piece[3], PSX_RAM_RESERVE - PSX_RAM_SIZE,
          MEM_RESERVE | MEM_COMMIT | MEM_REPLACE_PLACEHOLDER, PAGE_READWRITE,
          NULL, 0) == NULL) {
    return win_fail("linear memory commit");
  }

  mem->data = base;
  mem->data_end = base + total;
  mem->page_size = WASM_PAGE;
  mem->pages = total / WASM_PAGE;
  mem->max_pages = mem->pages;
  mem->size = total;
  mem->is64 = false;
  return 0;
}

int psx_memory_init(wasm_rt_memory_t *mem) { return win_allocate(mem); }

void psx_memory_free(wasm_rt_memory_t *mem) {
  UnmapViewOfFile(win_piece[0]);
  UnmapViewOfFile(win_piece[2]);
  VirtualFree(win_piece[1], 0, MEM_RELEASE);
  VirtualFree(win_piece[3], 0, MEM_RELEASE);
  mem->data = mem->data_end = NULL;
}
#else
int psx_memory_init(wasm_rt_memory_t *mem) {
  uint64_t pages = (PSX_RAM_BASE + PSX_RAM_RESERVE) / WASM_PAGE;

  wasm_rt_allocate_memory(mem, pages, pages, false, WASM_PAGE);
  return map_kuseg_mirror(mem->data);
}

void psx_memory_free(wasm_rt_memory_t *mem) { wasm_rt_free_memory(mem); }
#endif

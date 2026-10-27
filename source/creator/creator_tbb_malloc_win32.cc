/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup creator
 *
 * Use TBB's scalable allocator for the C run-time heap on Windows platforms where `tbbmalloc_proxy`
 * is unavailable (ARM64: the proxy patches x86/x64 machine code in `ucrtbase.dll`).
 *
 * Instead of patching code, the import address tables of Blender's own modules (the executable and
 * the DLLs and Python extensions shipped next to it) are redirected, so their `malloc`, `free`,
 * `realloc` etc. go to TBB. Memory allocated before the switch, or by modules that are not
 * redirected, is still released correctly: the replacements use TBB's "safer" entry points that
 * hand pointers TBB doesn't own back to the original CRT functions.
 *
 * Modules loaded later through `LoadLibrary*` from a redirected module are redirected right after
 * they load. Set `TBB_MALLOC_DISABLE_REPLACEMENT=1` to disable (same variable as `tbbmalloc_proxy`),
 * `BLENDER_TBB_MALLOC_REPLACEMENT_LOG=1` to print what was redirected.
 */

#if defined(WIN32) && defined(WITH_TBB_MALLOC_IAT)

#  include <windows.h>

#  include <psapi.h> /* `K32EnumProcessModules` (exported by kernel32, no extra library). */
#  include <cstdio>
#  include <cwchar>

#  include <tbb/scalable_allocator.h>

extern "C" {
/* Exported by `tbbmalloc.dll` for `tbbmalloc_proxy`; not part of the public headers. */
__declspec(dllimport) void __TBB_malloc_safer_free(void *ptr, void (*original_free)(void *));
__declspec(dllimport) void *__TBB_malloc_safer_realloc(void *ptr, size_t size, void *original);
__declspec(dllimport) void *__TBB_malloc_safer_aligned_realloc(void *ptr,
                                                                size_t size,
                                                                size_t alignment,
                                                                void *original);
__declspec(dllimport) size_t __TBB_malloc_safer_msize(void *ptr, size_t (*original_msize)(void *));
}

namespace {

/* Same layout as in `tbbmalloc_proxy` (`proxy.h`). */
struct OrigPtrs {
  void (*free)(void *);
  size_t (*msize)(void *);
};
struct OrigAlignedPtrs {
  void (*aligned_free)(void *);
  size_t (*aligned_msize)(void *, size_t, size_t);
};

void (*orig_free)(void *) = nullptr;
size_t (*orig_msize)(void *) = nullptr;
void (*orig_aligned_free)(void *) = nullptr;
size_t (*orig_aligned_msize)(void *, size_t, size_t) = nullptr;

void *repl_malloc(size_t size)
{
  return scalable_malloc(size);
}
void *repl_calloc(size_t num, size_t size)
{
  return scalable_calloc(num, size);
}
void repl_free(void *ptr)
{
  __TBB_malloc_safer_free(ptr, orig_free);
}
void *repl_realloc(void *ptr, size_t size)
{
  OrigPtrs orig = {orig_free, orig_msize};
  return __TBB_malloc_safer_realloc(ptr, size, &orig);
}
size_t repl_msize(void *ptr)
{
  return __TBB_malloc_safer_msize(ptr, orig_msize);
}
void *repl_aligned_malloc(size_t size, size_t alignment)
{
  return scalable_aligned_malloc(size, alignment > sizeof(void *) ? alignment : sizeof(void *));
}
void repl_aligned_free(void *ptr)
{
  __TBB_malloc_safer_free(ptr, orig_aligned_free);
}
void *repl_aligned_realloc(void *ptr, size_t size, size_t alignment)
{
  OrigAlignedPtrs orig = {orig_aligned_free, orig_aligned_msize};
  return __TBB_malloc_safer_aligned_realloc(ptr, size, alignment, &orig);
}

HMODULE(WINAPI *orig_LoadLibraryA)(LPCSTR) = nullptr;
HMODULE(WINAPI *orig_LoadLibraryW)(LPCWSTR) = nullptr;
HMODULE(WINAPI *orig_LoadLibraryExA)(LPCSTR, HANDLE, DWORD) = nullptr;
HMODULE(WINAPI *orig_LoadLibraryExW)(LPCWSTR, HANDLE, DWORD) = nullptr;
void redirect_new_modules();

HMODULE WINAPI repl_LoadLibraryA(LPCSTR name)
{
  HMODULE module = orig_LoadLibraryA(name);
  if (module) {
    redirect_new_modules();
  }
  return module;
}
HMODULE WINAPI repl_LoadLibraryW(LPCWSTR name)
{
  HMODULE module = orig_LoadLibraryW(name);
  if (module) {
    redirect_new_modules();
  }
  return module;
}
constexpr DWORD DATA_ONLY_FLAGS = LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_DATAFILE_EXCLUSIVE |
                                  LOAD_LIBRARY_AS_IMAGE_RESOURCE;
HMODULE WINAPI repl_LoadLibraryExA(LPCSTR name, HANDLE file, DWORD flags)
{
  HMODULE module = orig_LoadLibraryExA(name, file, flags);
  if (module && !(flags & DATA_ONLY_FLAGS)) {
    redirect_new_modules();
  }
  return module;
}
HMODULE WINAPI repl_LoadLibraryExW(LPCWSTR name, HANDLE file, DWORD flags)
{
  HMODULE module = orig_LoadLibraryExW(name, file, flags);
  if (module && !(flags & DATA_ONLY_FLAGS)) {
    redirect_new_modules();
  }
  return module;
}

struct Replacement {
  const char *name;
  void *function;
};

const Replacement heap_replacements[] = {
    {"malloc", reinterpret_cast<void *>(repl_malloc)},
    {"calloc", reinterpret_cast<void *>(repl_calloc)},
    {"free", reinterpret_cast<void *>(repl_free)},
    {"realloc", reinterpret_cast<void *>(repl_realloc)},
    {"_msize", reinterpret_cast<void *>(repl_msize)},
    {"_aligned_malloc", reinterpret_cast<void *>(repl_aligned_malloc)},
    {"_aligned_free", reinterpret_cast<void *>(repl_aligned_free)},
    {"_aligned_realloc", reinterpret_cast<void *>(repl_aligned_realloc)},
};

const Replacement loader_replacements[] = {
    {"LoadLibraryA", reinterpret_cast<void *>(repl_LoadLibraryA)},
    {"LoadLibraryW", reinterpret_cast<void *>(repl_LoadLibraryW)},
    {"LoadLibraryExA", reinterpret_cast<void *>(repl_LoadLibraryExA)},
    {"LoadLibraryExW", reinterpret_cast<void *>(repl_LoadLibraryExW)},
};

bool is_heap_dll(const char *name)
{
  return _stricmp(name, "api-ms-win-crt-heap-l1-1-0.dll") == 0 || _stricmp(name, "ucrtbase.dll") == 0;
}

bool is_loader_dll(const char *name)
{
  return _stricmp(name, "kernel32.dll") == 0 || _strnicmp(name, "api-ms-win-core-libraryloader-", 30) == 0;
}

constexpr int MAX_MODULES = 2048;
HMODULE redirected[MAX_MODULES];
int redirected_len = 0;
SRWLOCK lock = SRWLOCK_INIT;
wchar_t install_dir[MAX_PATH];
size_t install_dir_len = 0;
bool log_enabled = false;
int total_entries = 0;

void write_pointer(void **slot, void *value)
{
  DWORD old_protect;
  if (VirtualProtect(slot, sizeof(void *), PAGE_READWRITE, &old_protect)) {
    *slot = value;
    VirtualProtect(slot, sizeof(void *), old_protect, &old_protect);
  }
}

/** Redirect the import table of one module. Returns the number of patched entries. */
int redirect_module(HMODULE module)
{
  BYTE *base = reinterpret_cast<BYTE *>(module);
  const IMAGE_DOS_HEADER *dos = reinterpret_cast<const IMAGE_DOS_HEADER *>(base);
  if (dos->e_magic != IMAGE_DOS_SIGNATURE) {
    return 0;
  }
  const IMAGE_NT_HEADERS *nt = reinterpret_cast<const IMAGE_NT_HEADERS *>(base + dos->e_lfanew);
  if (nt->Signature != IMAGE_NT_SIGNATURE) {
    return 0;
  }
  const IMAGE_DATA_DIRECTORY &dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
  if (dir.VirtualAddress == 0) {
    return 0;
  }
  int patched = 0;
  for (const IMAGE_IMPORT_DESCRIPTOR *desc = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR *>(
           base + dir.VirtualAddress);
       desc->Name != 0;
       desc++)
  {
    const char *dll = reinterpret_cast<const char *>(base + desc->Name);
    const Replacement *table = nullptr;
    size_t table_len = 0;
    if (is_heap_dll(dll)) {
      table = heap_replacements;
      table_len = ARRAYSIZE(heap_replacements);
    }
    else if (is_loader_dll(dll)) {
      table = loader_replacements;
      table_len = ARRAYSIZE(loader_replacements);
    }
    if (table == nullptr || desc->OriginalFirstThunk == 0) {
      continue;
    }
    const IMAGE_THUNK_DATA *names = reinterpret_cast<const IMAGE_THUNK_DATA *>(
        base + desc->OriginalFirstThunk);
    IMAGE_THUNK_DATA *slots = reinterpret_cast<IMAGE_THUNK_DATA *>(base + desc->FirstThunk);
    for (; names->u1.AddressOfData != 0; names++, slots++) {
      if (IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal)) {
        continue;
      }
      const IMAGE_IMPORT_BY_NAME *import = reinterpret_cast<const IMAGE_IMPORT_BY_NAME *>(
          base + names->u1.AddressOfData);
      for (size_t i = 0; i < table_len; i++) {
        if (strcmp(import->Name, table[i].name) == 0) {
          void **slot = reinterpret_cast<void **>(&slots->u1.Function);
          if (*slot != table[i].function) {
            write_pointer(slot, table[i].function);
            patched++;
          }
          break;
        }
      }
    }
  }
  return patched;
}

/** Only Blender's own binaries: those installed under the executable's directory. */
bool is_blender_module(HMODULE module)
{
  wchar_t path[MAX_PATH];
  const DWORD len = GetModuleFileNameW(module, path, MAX_PATH);
  if (len == 0 || len >= MAX_PATH || len < install_dir_len) {
    return false;
  }
  if (_wcsnicmp(path, install_dir, install_dir_len) != 0) {
    return false;
  }
  const wchar_t *name = wcsrchr(path, L'\\');
  /* TBB's allocator itself must keep using the CRT. */
  return !(name && _wcsicmp(name + 1, L"tbbmalloc.dll") == 0);
}

void redirect_new_modules()
{
  HMODULE modules[MAX_MODULES];
  DWORD needed = 0;
  if (!K32EnumProcessModules(GetCurrentProcess(), modules, sizeof(modules), &needed)) {
    return;
  }
  const DWORD found = needed / DWORD(sizeof(HMODULE));
  const int count = int(found < DWORD(MAX_MODULES) ? found : DWORD(MAX_MODULES));
  AcquireSRWLockExclusive(&lock);
  for (int i = 0; i < count; i++) {
    bool known = false;
    for (int j = 0; j < redirected_len && !known; j++) {
      known = redirected[j] == modules[i];
    }
    if (known || redirected_len >= MAX_MODULES || !is_blender_module(modules[i])) {
      continue;
    }
    redirected[redirected_len++] = modules[i];
    const int patched = redirect_module(modules[i]);
    total_entries += patched;
    if (log_enabled) {
      wchar_t path[MAX_PATH];
      GetModuleFileNameW(modules[i], path, MAX_PATH);
      fwprintf(stderr, L"tbbmalloc redirect: %ls (%d entries)\n", path, patched);
    }
  }
  ReleaseSRWLockExclusive(&lock);
}

bool env_enabled(const wchar_t *name)
{
  wchar_t value[8];
  const DWORD len = GetEnvironmentVariableW(name, value, ARRAYSIZE(value));
  return len > 0 && len < ARRAYSIZE(value) && wcscmp(value, L"0") != 0;
}

void init()
{
  if (env_enabled(L"TBB_MALLOC_DISABLE_REPLACEMENT")) {
    return;
  }
  log_enabled = env_enabled(L"BLENDER_TBB_MALLOC_REPLACEMENT_LOG");
  HMODULE crt = GetModuleHandleW(L"ucrtbase.dll");
  HMODULE kernel = GetModuleHandleW(L"kernel32.dll");
  if (crt == nullptr || kernel == nullptr) {
    return;
  }
  orig_free = reinterpret_cast<decltype(orig_free)>(GetProcAddress(crt, "free"));
  orig_msize = reinterpret_cast<decltype(orig_msize)>(GetProcAddress(crt, "_msize"));
  orig_aligned_free = reinterpret_cast<decltype(orig_aligned_free)>(
      GetProcAddress(crt, "_aligned_free"));
  orig_aligned_msize = reinterpret_cast<decltype(orig_aligned_msize)>(
      GetProcAddress(crt, "_aligned_msize"));
  orig_LoadLibraryA = reinterpret_cast<decltype(orig_LoadLibraryA)>(
      GetProcAddress(kernel, "LoadLibraryA"));
  orig_LoadLibraryW = reinterpret_cast<decltype(orig_LoadLibraryW)>(
      GetProcAddress(kernel, "LoadLibraryW"));
  orig_LoadLibraryExA = reinterpret_cast<decltype(orig_LoadLibraryExA)>(
      GetProcAddress(kernel, "LoadLibraryExA"));
  orig_LoadLibraryExW = reinterpret_cast<decltype(orig_LoadLibraryExW)>(
      GetProcAddress(kernel, "LoadLibraryExW"));
  if (!orig_free || !orig_msize || !orig_aligned_free || !orig_aligned_msize ||
      !orig_LoadLibraryA || !orig_LoadLibraryW || !orig_LoadLibraryExA || !orig_LoadLibraryExW)
  {
    return;
  }
  const DWORD len = GetModuleFileNameW(nullptr, install_dir, MAX_PATH);
  if (len == 0 || len >= MAX_PATH) {
    return;
  }
  wchar_t *slash = wcsrchr(install_dir, L'\\');
  if (slash == nullptr) {
    return;
  }
  slash[1] = L'\0';
  install_dir_len = wcslen(install_dir);
  redirect_new_modules();
  if (log_enabled) {
    fprintf(stderr,
            "tbbmalloc redirect: %d modules, %d import entries\n",
            redirected_len,
            total_entries);
  }
}

/* Run before the executable's own static constructors (`lib` runs after the CRT's `compiler`
 * initializers and before `user` ones), so nearly all of Blender's allocations use TBB. */
#  pragma warning(disable : 4073)
#  pragma init_seg(lib)
struct Init {
  Init()
  {
    init();
  }
} init_instance;

}  // namespace

#endif /* WIN32 && WITH_TBB_MALLOC_IAT */

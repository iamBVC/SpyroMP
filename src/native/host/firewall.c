/* src/native/host/firewall.c — lets other players reach a hosted game.
 *
 * Windows Firewall drops packets that come in unasked, so a host's players
 * never get through unless a rule lets the game's UDP port in. When hosting,
 * the game looks for its rule ("SpyroMP UDP <port>", any program, any network
 * profile) and, when there is none, asks Windows to add it: the user sees the
 * usual administrator prompt (UAC) once, and the rule stays for later games.
 * Declining it only means players from outside can't join; the game goes on.
 * The router still has to forward the port to this PC (README). */

#include "firewall.h"

#include <stdio.h>
#include <stdlib.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>

#define FW_CHECK_MS 5000
#define FW_ADD_MS 60000 /* the prompt waits for the user */

/* Runs netsh with ARGS, hidden: its exit code, -1 when it could not run. */
static int run_netsh(const wchar_t *args) {
  wchar_t cmd[512];
  STARTUPINFOW si;
  PROCESS_INFORMATION pi;
  DWORD code = (DWORD)-1;

  _snwprintf(cmd, sizeof(cmd) / sizeof(cmd[0]), L"netsh.exe %ls", args);
  cmd[sizeof(cmd) / sizeof(cmd[0]) - 1] = 0;
  ZeroMemory(&si, sizeof(si));
  si.cb = sizeof(si);
  ZeroMemory(&pi, sizeof(pi));
  if (!CreateProcessW(NULL, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL,
                      NULL, &si, &pi)) {
    return -1;
  }
  if (WaitForSingleObject(pi.hProcess, FW_CHECK_MS) == WAIT_OBJECT_0) {
    GetExitCodeProcess(pi.hProcess, &code);
  }
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  return (int)code;
}

void firewall_open_port(int port) {
  wchar_t args[512];
  SHELLEXECUTEINFOW sei;
  DWORD code = (DWORD)-1;

  if (getenv("SPYROMP_NO_FIREWALL") != NULL) {
    return;
  }
  _snwprintf(args, sizeof(args) / sizeof(args[0]),
             L"advfirewall firewall show rule name=\"SpyroMP UDP %d\" dir=in",
             port);
  args[sizeof(args) / sizeof(args[0]) - 1] = 0;
  if (run_netsh(args) == 0) {
    printf("mp: firewall rule for UDP port %d found\n", port);
    return;
  }
  printf("mp: no firewall rule lets UDP port %d in: asking Windows to add "
         "one (administrator prompt)\n",
         port);
  fflush(stdout);
  _snwprintf(args, sizeof(args) / sizeof(args[0]),
             L"advfirewall firewall add rule name=\"SpyroMP UDP %d\" dir=in "
             L"action=allow protocol=UDP localport=%d profile=any",
             port, port);
  args[sizeof(args) / sizeof(args[0]) - 1] = 0;
  ZeroMemory(&sei, sizeof(sei));
  sei.cbSize = sizeof(sei);
  sei.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC;
  sei.lpVerb = L"runas";
  sei.lpFile = L"netsh.exe";
  sei.lpParameters = args;
  sei.nShow = SW_HIDE;
  if (!ShellExecuteExW(&sei)) {
    if (GetLastError() == ERROR_CANCELLED) {
      printf("mp: the firewall rule was not added (the prompt was "
             "declined): players outside this PC may not get in\n");
    } else {
      printf("mp: could not ask for the firewall rule (error %lu)\n",
             (unsigned long)GetLastError());
    }
    return;
  }
  if (sei.hProcess != NULL) {
    if (WaitForSingleObject(sei.hProcess, FW_ADD_MS) == WAIT_OBJECT_0) {
      GetExitCodeProcess(sei.hProcess, &code);
    }
    CloseHandle(sei.hProcess);
  }
  if (code == 0) {
    printf("mp: firewall rule added: UDP port %d is open to other players\n",
           port);
  } else {
    printf("mp: adding the firewall rule failed (netsh exit %ld)\n",
           (long)code);
  }
}

#else

void firewall_open_port(int port) { (void)port; }

#endif

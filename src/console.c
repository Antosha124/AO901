#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <fcntl.h>
#include <io.h>
#include <stdio.h>
#include <stdlib.h>

#include "vm.h"

#define RX_RING_CAP 4096u

static HANDLE g_stdin = INVALID_HANDLE_VALUE;
static HANDLE g_stdout = INVALID_HANDLE_VALUE;
static HANDLE g_input_thread = NULL;

static int   g_in_is_console = 0;
static int   g_out_is_console = 0;
static DWORD g_orig_in_mode = 0;
static DWORD g_orig_out_mode = 0;
static UINT  g_orig_in_cp = 0;
static UINT  g_orig_out_cp = 0;

static volatile LONG g_initialized = 0;
static volatile LONG g_restored = 0;
static volatile LONG g_stop_reader = 0;
static volatile LONG g_exit_requested = 0;

static CRITICAL_SECTION g_rx_cs;
static int g_rx_cs_ready = 0;
static uint8_t  g_rx_ring[RX_RING_CAP];
static uint32_t g_rx_head = 0;
static uint32_t g_rx_tail = 0;

static void rx_push_byte(uint8_t b) {
    EnterCriticalSection(&g_rx_cs);
    uint32_t next = (g_rx_head + 1u) & (RX_RING_CAP - 1u);
    if (next != g_rx_tail) {
        g_rx_ring[g_rx_head] = b;
        g_rx_head = next;
    }
    LeaveCriticalSection(&g_rx_cs);
}

static DWORD WINAPI input_reader_proc(LPVOID param) {
    (void)param;
    int ctrl_a_pending = 0;
    uint8_t buf[64];
    DWORD nread = 0;

    while (!InterlockedCompareExchange(&g_stop_reader, 0, 0)) {
        BOOL ok = ReadFile(g_stdin, buf, (DWORD)sizeof(buf), &nread, NULL);
        if (!ok || nread == 0) {
            if (ctrl_a_pending) {
                rx_push_byte(0x01u);
                ctrl_a_pending = 0;
            }
            break;
        }

        for (DWORD i = 0; i < nread; i++) {
            uint8_t ch = buf[i];
            if (ctrl_a_pending) {
                ctrl_a_pending = 0;
                if (ch == 'x' || ch == 'X') {
                    InterlockedExchange(&g_exit_requested, 1);
                    return 0;
                }
                if (ch == 0x01u) {
                    rx_push_byte(0x01u);
                } else {
                    rx_push_byte(0x01u);
                    rx_push_byte(ch);
                }
            } else {
                if (ch == 0x01u) {
                    ctrl_a_pending = 1;
                } else {
                    rx_push_byte(ch);
                }
            }
        }
    }
    return 0;
}

static BOOL WINAPI console_ctrl_handler(DWORD ctrl_type) {
    switch (ctrl_type) {
    case CTRL_C_EVENT:
    case CTRL_BREAK_EVENT:
    case CTRL_CLOSE_EVENT:
    case CTRL_SHUTDOWN_EVENT:
        console_restore();
        InterlockedExchange(&g_exit_requested, 1);
        return FALSE;
    default:
        return FALSE;
    }
}

void console_restore(void) {
    if (!InterlockedCompareExchange(&g_initialized, 0, 0)) {
        return;
    }
    if (InterlockedCompareExchange(&g_restored, 1, 0) != 0) {
        return;
    }

    InterlockedExchange(&g_stop_reader, 1);
    if (g_input_thread != NULL) {
        CancelIoEx(g_stdin, NULL);
        WaitForSingleObject(g_input_thread, 20);
        CloseHandle(g_input_thread);
        g_input_thread = NULL;
    }

    fflush(stdout);

    if (g_in_is_console && g_stdin != INVALID_HANDLE_VALUE) {
        SetConsoleMode(g_stdin, g_orig_in_mode);
    }
    if (g_out_is_console && g_stdout != INVALID_HANDLE_VALUE) {
        SetConsoleMode(g_stdout, g_orig_out_mode);
    }
    if (g_orig_in_cp != 0) {
        SetConsoleCP(g_orig_in_cp);
    }
    if (g_orig_out_cp != 0) {
        SetConsoleOutputCP(g_orig_out_cp);
    }
}

void console_init(void) {
    if (InterlockedCompareExchange(&g_initialized, 1, 0) != 0) {
        return;
    }

    InitializeCriticalSection(&g_rx_cs);
    g_rx_cs_ready = 1;

    if (GetConsoleWindow() == NULL &&
        GetFileType(GetStdHandle(STD_OUTPUT_HANDLE)) == FILE_TYPE_UNKNOWN) {
        if (AllocConsole()) {
            FILE *dummy = NULL;
            freopen_s(&dummy, "CONIN$", "r", stdin);
            freopen_s(&dummy, "CONOUT$", "w", stdout);
            freopen_s(&dummy, "CONOUT$", "w", stderr);
        }
    }

    g_stdin = GetStdHandle(STD_INPUT_HANDLE);
    g_stdout = GetStdHandle(STD_OUTPUT_HANDLE);

    g_orig_in_cp = GetConsoleCP();
    g_orig_out_cp = GetConsoleOutputCP();
    SetConsoleCP(CP_UTF8);
    SetConsoleOutputCP(CP_UTF8);

    if (g_stdout != INVALID_HANDLE_VALUE && GetConsoleMode(g_stdout, &g_orig_out_mode)) {
        g_out_is_console = 1;
        DWORD out_mode = g_orig_out_mode | ENABLE_PROCESSED_OUTPUT | ENABLE_VIRTUAL_TERMINAL_PROCESSING;
        if (!SetConsoleMode(g_stdout, out_mode)) {
            SetConsoleMode(g_stdout, g_orig_out_mode | ENABLE_PROCESSED_OUTPUT);
        }
    }

    if (g_stdin != INVALID_HANDLE_VALUE && GetConsoleMode(g_stdin, &g_orig_in_mode)) {
        g_in_is_console = 1;
        DWORD raw_clear = ENABLE_LINE_INPUT | ENABLE_ECHO_INPUT | ENABLE_PROCESSED_INPUT
                        | ENABLE_WINDOW_INPUT | ENABLE_MOUSE_INPUT;
        DWORD in_mode = (g_orig_in_mode & ~raw_clear) | ENABLE_VIRTUAL_TERMINAL_INPUT;
        if (!SetConsoleMode(g_stdin, in_mode)) {
            SetConsoleMode(g_stdin, g_orig_in_mode & ~raw_clear);
        }
        SetConsoleTitleA("AO901 - RISC-V Linux Console VM (Ctrl-A x to exit)");
    }

    setvbuf(stdout, NULL, _IONBF, 0);
    _setmode(_fileno(stdout), _O_BINARY);

    atexit(console_restore);
    SetConsoleCtrlHandler(console_ctrl_handler, TRUE);

    if (g_stdin != INVALID_HANDLE_VALUE) {
        g_input_thread = CreateThread(NULL, 0, input_reader_proc, NULL, 0, NULL);
    }
}

int console_rx_available(void) {
    if (!g_rx_cs_ready) {
        return 0;
    }
    EnterCriticalSection(&g_rx_cs);
    int avail = (g_rx_head != g_rx_tail) ? 1 : 0;
    LeaveCriticalSection(&g_rx_cs);
    return avail;
}

int console_rx_pop(uint8_t *out_byte) {
    if (!g_rx_cs_ready) {
        return 0;
    }
    EnterCriticalSection(&g_rx_cs);
    int got = 0;
    if (g_rx_head != g_rx_tail) {
        *out_byte = g_rx_ring[g_rx_tail];
        g_rx_tail = (g_rx_tail + 1u) & (RX_RING_CAP - 1u);
        got = 1;
    }
    LeaveCriticalSection(&g_rx_cs);
    return got;
}

void console_tx_byte(rv32_vm_t *vm, uint8_t byte) {
    vm->tx_buf[vm->tx_len++] = byte;
    if (byte == '\n' || vm->tx_len >= sizeof(vm->tx_buf)) {
        console_flush(vm);
    }
}

void console_flush(rv32_vm_t *vm) {
    if (vm->tx_len > 0) {
        fwrite(vm->tx_buf, 1, vm->tx_len, stdout);
        fflush(stdout);
        vm->tx_len = 0;
    }
}

int console_exit_requested(void) {
    return InterlockedCompareExchange(&g_exit_requested, 0, 0) != 0;
}

void console_sleep_ms(uint32_t ms) {
    Sleep(ms);
}

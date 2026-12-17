# AO901 (`minivm.exe`)

Нативная консольная виртуальная машина RISC-V (`RV32IMA + Zicsr + Zifencei`) на чистом C11 для Windows (x64), способная загружать реальное ядро Linux с BusyBox прямо в Windows Terminal / PowerShell без WSL, Hyper-V и сторонних библиотек.

## Архитектура

- **Язык и зависимости:** чистый C11, только стандартная библиотека C и Win32 API (`<windows.h>`).
- **Гостевой CPU:** 32-битный RISC-V `RV32IMA + Zicsr + Zifencei` (режимы `M-mode` и `U-mode` для `riscv-minimal-nommu`).
- **Карта памяти и периферия:**
  - `0x80000000` — плоский массив RAM (`VirtualAlloc`, по умолчанию 64 MiB).
  - `0x10000000` — UART 16550A / 8250 (консольный ввод-вывод).
  - `0x11000000` — таймер CLINT (`msip`, `mtime`, `mtimecmp` с базой 1 МГц через `QueryPerformanceCounter`).
  - `0x11100000` — SYSCON (`0x5555` poweroff, `0x7777` reboot).
- **Консоль Windows:** поддержка ANSI/VT100 (`ENABLE_VIRTUAL_TERMINAL_PROCESSING`), неблокирующий посимвольный raw-ввод через отдельный Win32-поток, гарантированное восстановление режима консоли через `atexit` и `SetConsoleCtrlHandler`, выход из ВМ по `Ctrl-A x` (как в QEMU).
- **Производительность:** пакетное выполнение по 1024 инструкции в главном цикле перед синхронизацией таймера и сбросом буфера вывода, с энергосберегающим ожиданием в `WFI`.

## Структура проекта

```text
AO901/
├── .gitignore
├── Makefile
├── build.bat
├── README.md
├── src/
│   ├── vm.h                # Состояние CPU, карта памяти, inline RAM-доступ
│   ├── cpu.c               # Декодер/исполнитель RV32IMA + Zicsr + Zifencei + прерывания
│   ├── mmio.c              # UART 16550A, CLINT, SYSCON
│   ├── console.c           # Win32 VT100 консоль, raw-ввод, Ctrl-A x, восстановление режима
│   └── main.c              # CLI (--kernel, --dtb, --mem, --test), загрузчик Image/ELF и DTB
└── scripts/
    ├── make_dtb.py         # Генератор Flattened Device Tree (.dtb) без внешних утилит
    ├── prepare_guest.py    # Загрузка образа Linux RV32IMA (BusyBox) и сборка rv32.dtb
    └── e2e_test.py         # Автоматический E2E-тест загрузки Linux и команд в shell
```

## Быстрый старт (PowerShell / Windows Terminal)

### 1. Сборка

Через `build.bat` (MinGW-w64 / MSYS2 GCC):

```powershell
.\build.bat
```

Или через `make`:

```powershell
make
```

### 2. Проверка ядра CPU + UART (Этап 1)

```powershell
.\minivm.exe --test
```

Ожидаемый вывод: `RISCV_OK`.

### 3. Подготовка гостевого образа Linux и DTB

```powershell
python scripts/prepare_guest.py --mem 64
```

Скрипт скачивает готовый образ `linux-6.1.14-rv32nommu-cnl-1.zip`, извлекает `guest/Image` и генерирует `guest/rv32.dtb`.

### 4. Интерактивный запуск

Запустите `run.bat` или сам `minivm.exe` двойным кликом (при запуске без аргументов `minivm.exe` автоматически находит `guest\Image` и `guest\rv32.dtb`, а при их отсутствии запускает `scripts\prepare_guest.py`), либо вручную из PowerShell / Windows Terminal:

```powershell
.\minivm.exe --kernel guest/Image --dtb guest/rv32.dtb --mem 64
```

* Логин по умолчанию в Buildroot-образе: `root` (без пароля).
* Выход из ВМ: нажмите `Ctrl-A`, затем `x`.

### 5. Автоматический E2E-тест

```powershell
python scripts/e2e_test.py
```

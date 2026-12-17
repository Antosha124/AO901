CC = gcc
CFLAGS = -std=c11 -O3 -march=native -Wall -Wextra
TARGET = minivm.exe
SRCS = src/main.c src/cpu.c src/mmio.c src/console.c

all: $(TARGET)

$(TARGET): $(SRCS) src/vm.h
	$(CC) $(CFLAGS) $(SRCS) -o $(TARGET)

test-cpu: $(TARGET)
	./$(TARGET) --test

prepare-guest:
	python scripts/prepare_guest.py --mem 64

test-e2e: $(TARGET) prepare-guest
	python scripts/e2e_test.py

run: $(TARGET) prepare-guest
	./$(TARGET) --kernel guest/Image --dtb guest/rv32.dtb --mem 64

clean:
	python -c "import os; os.remove('$(TARGET)') if os.path.exists('$(TARGET)') else None"

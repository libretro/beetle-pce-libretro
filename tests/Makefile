# make -C tests check        builds the harness and tests the core one level up
# make -C tests hash OPTS="seed=2 sgx"

ifeq ($(OS),Windows_NT)
EXE    := .exe
CORE   ?= ../mednafen_pce_libretro.dll
else
LIBS   := -ldl
ifeq ($(shell uname -s),Darwin)
LIBS   :=
CORE   ?= ../mednafen_pce_libretro.dylib
endif
CORE   ?= ../mednafen_pce_libretro.so
endif

CC     ?= gcc
CFLAGS ?= -O2 -Wall
TARGET := core_test$(EXE)
LEC    := ../mednafen/cdrom/sector_lec

all: $(TARGET)

$(TARGET): core_test.c core_test_disc.h core_test_check.h core_test_ogg.h $(LEC).c $(LEC).h
	$(CC) -std=gnu89 $(CFLAGS) -I../libretro-common/include -o $@ core_test.c $(LEC).c $(LIBS)

check: $(TARGET)
	./$(TARGET) $(CORE) check

hash bench: $(TARGET)
	./$(TARGET) $(CORE) $@ $(OPTS)

clean:
	rm -f $(TARGET)

.PHONY: all check hash bench clean

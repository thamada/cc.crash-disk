# 変更可能な実行パラメータ
# 例: make run DURATION=10 THREADS=4 FILE_SIZE_MB=16
DURATION     ?= 0
FILE_SIZE_MB ?= 32
THREADS      ?= 256
BLOCK_SIZE   ?= 4096

CC      := gcc
CFLAGS  := -O2 -Wall -Wextra -Werror -pthread -std=c11
LDFLAGS := -pthread

CPPFLAGS := -Isrc \
	-DDURATION=$(DURATION) \
	-DFILE_SIZE_MB=$(FILE_SIZE_MB) \
	-DTHREADS=$(THREADS) \
	-DBLOCK_SIZE=$(BLOCK_SIZE)

TARGET := crash-disk
SRCS   := src/main.c src/io_worker.c src/stats.c src/meminfo.c src/display.c src/blkqueue.c
OBJS   := $(SRCS:.c=.o)
PARAM_STAMP := .build-params

.PHONY: all run clean FORCE

all: $(TARGET)

$(TARGET): $(OBJS) $(PARAM_STAMP)
	$(CC) $(CFLAGS) -o $@ $(OBJS) $(LDFLAGS)

$(PARAM_STAMP): FORCE
	@echo '$(DURATION) $(FILE_SIZE_MB) $(THREADS) $(BLOCK_SIZE)' | cmp -s - $@ || \
		echo '$(DURATION) $(FILE_SIZE_MB) $(THREADS) $(BLOCK_SIZE)' > $@

src/%.o: src/%.c src/bench.h $(PARAM_STAMP)
	$(CC) $(CFLAGS) $(CPPFLAGS) -c -o $@ $<

run: $(TARGET)
	./$(TARGET)

clean:
	rm -f $(TARGET) $(OBJS) $(PARAM_STAMP)

FORCE:

# 変更可能な実行パラメータ
# 例: make run DURATION=10 THREADS=4 FILE_SIZE_MB=16
# 一覧: make help
DURATION     ?= 0
FILE_SIZE_MB ?= 512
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

.PHONY: all run clean help FORCE

all: $(TARGET)

help:
	@echo "cc.crash-disk — ストレージ I/O とページキャッシュ観察ベンチマーク"
	@echo
	@echo "使い方:"
	@echo "  make              crash-disk をビルドする"
	@echo "  make run          ベンチマークを実行する"
	@echo "  make clean        実行ファイル、オブジェクト、.build-params を削除する"
	@echo "  make help         このヘルプを表示する"
	@echo
	@echo "実行パラメータ（Makefile 変数。変更は再ビルドで反映）:"
	@printf "  %-22s %s\n" "DURATION=$(DURATION)" "実行時間（秒）。0 は無制限。範囲 0〜86400（既定 0）"
	@printf "  %-22s %s\n" "FILE_SIZE_MB=$(FILE_SIZE_MB)" "一時ファイルサイズ（MiB）。範囲 1〜4096（既定 512）"
	@printf "  %-22s %s\n" "THREADS=$(THREADS)" "I/O ワーカー数。範囲 1〜256（既定 256）"
	@printf "  %-22s %s\n" "BLOCK_SIZE=$(BLOCK_SIZE)" "1 回の I/O サイズ（バイト）。2 のべき乗、512〜65536（既定 4096）"
	@echo
	@echo "例:"
	@echo "  make run"
	@echo "  make run DURATION=10 THREADS=4 FILE_SIZE_MB=16"
	@echo
	@echo "端末実行中の操作:"
	@echo "  上下矢印  つまみ選択（THR / GAP / LOCK）"
	@echo "  左右矢印  選択中のつまみを変更"
	@echo
	@echo "隔離された検証環境で使用してください。実行中は Ctrl+C で停止できます。"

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

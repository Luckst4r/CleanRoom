CC      ?= cc
CFLAGS  ?= -Wall -Wextra -O2 -std=c99
BUILD   := build

.PHONY: all test clean

all: $(BUILD)/libbm1720.a

$(BUILD):
	@mkdir -p $(BUILD)

$(BUILD)/bm1720.o: bm1720.c bm1720.h bm1720_pll_table.h | $(BUILD)
	$(CC) $(CFLAGS) -I. -c $< -o $@

$(BUILD)/libbm1720.a: $(BUILD)/bm1720.o
	$(AR) rcs $@ $^

$(BUILD)/test_bm1720: test_bm1720.c bm1720.c bm1720.h bm1720_pll_table.h | $(BUILD)
	$(CC) $(CFLAGS) -I. test_bm1720.c bm1720.c -o $@

test: $(BUILD)/test_bm1720
	@$(BUILD)/test_bm1720

clean:
	rm -rf $(BUILD)

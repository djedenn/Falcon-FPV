ROOT := ../..
FALCON_LINK_DIR := $(ROOT)/libs/falcon-link
WAYBEAM_DIR := $(ROOT)/third_party/waybeam
DEVOURER_DIR := $(ROOT)/third_party/devourer

TC_BIN ?= $(HOME)/.cache/falcon/toolchain.sigmastar-infinity6e/bin
CC_ARM ?= $(TC_BIN)/arm-openipc-linux-gnueabihf-gcc
CXX_ARM ?= $(TC_BIN)/arm-openipc-linux-gnueabihf-g++
AR_ARM ?= $(TC_BIN)/arm-openipc-linux-gnueabihf-ar
STRIP_ARM ?= $(TC_BIN)/arm-openipc-linux-gnueabihf-strip

SYSROOT_ARM ?= $(HOME)/.cache/falcon/arm-sysroot
DEVOURER_BUILD ?= $(HOME)/.cache/falcon/build-devourer-arm

C_WARN := -std=c11 -Wall -Wextra -Werror
CXX_WARN := -std=c++20 -Wall -Wextra -Werror

# Firmware identity stamped into falcon-air at compile time. firmware/build_falcon_image.sh
# always passes these explicitly so the running binary and /etc/falcon-release match.
FALCON_GIT_HASH ?= $(shell git -C $(ROOT) rev-parse --short=12 HEAD 2>/dev/null || echo unknown)
FALCON_GIT_DIRTY ?= $(shell git -C $(ROOT) status --porcelain --untracked-files=no -- air libs third_party 2>/dev/null | grep -q . && echo 1 || echo 0)
FALCON_GIT_COMMIT ?= $(FALCON_GIT_HASH)$(if $(filter 1,$(FALCON_GIT_DIRTY)),-dirty)
FALCON_BUILD_TIME ?= $(shell date -u +%Y-%m-%dT%H:%M:%SZ)
FALCON_FW_VERSION ?= 1.0.0
FW_DEFS := -DFALCON_GIT_COMMIT='"$(FALCON_GIT_COMMIT)"' \
           -DFALCON_GIT_DIRTY=$(FALCON_GIT_DIRTY) \
           -DFALCON_BUILD_TIME='"$(FALCON_BUILD_TIME)"' \
           -DFALCON_FW_VERSION='"$(FALCON_FW_VERSION)"'

INC_COMMON := -Isrc -I$(FALCON_LINK_DIR)/include -I$(WAYBEAM_DIR)/include -I$(WAYBEAM_DIR)/lib

OUT_DIR := $(ROOT)/out/star6e
BUILD_ARM := build-arm

C_APP_SRCS := \
	src/config.c \
	src/httpd.c \
	src/msp_uart.c \
	src/supervisor_logic.c \
	src/tx_worker.c \
	src/main.c

# cJSON, venc_frame_ring, h26x_util are compiled from upstream sources without -Werror
# to keep upstream warning flags clean, while all Falcon C11/C++20 code uses -Werror.
UPSTREAM_SRCS := \
	$(WAYBEAM_DIR)/lib/cJSON.c \
	$(WAYBEAM_DIR)/src/venc_frame_ring.c \
	$(WAYBEAM_DIR)/src/h26x_util.c

FALCON_LINK_SRCS := \
	$(FALCON_LINK_DIR)/src/crc16.c \
	$(FALCON_LINK_DIR)/src/rs_gf256.c \
	$(FALCON_LINK_DIR)/src/falcon_link.c

HOST_CC ?= cc
SAN_FLAGS ?=

.PHONY: all test arm-devourer arm-afpacket arm-shim clean

all: test arm-devourer arm-afpacket arm-shim

test:
	$(HOST_CC) $(C_WARN) -O2 $(SAN_FLAGS) $(FW_DEFS) -D_GNU_SOURCE -Isrc -I$(FALCON_LINK_DIR)/include -I$(WAYBEAM_DIR)/lib -I$(WAYBEAM_DIR)/include \
		src/config.c src/supervisor_logic.c src/msp_uart.c src/ota.c src/httpd.c src/tx_worker.c \
		$(FALCON_LINK_SRCS) $(WAYBEAM_DIR)/src/venc_frame_ring.c $(WAYBEAM_DIR)/src/h26x_util.c $(WAYBEAM_DIR)/lib/cJSON.c \
		tests/test_supervisor_config.c \
		-pthread -o test_supervisor_config
	./test_supervisor_config

$(BUILD_ARM):
	mkdir -p $(BUILD_ARM) $(OUT_DIR)

arm-devourer: $(BUILD_ARM)
	$(CC_ARM) $(C_WARN) -O2 $(FW_DEFS) -D_GNU_SOURCE $(INC_COMMON) -c src/config.c -o $(BUILD_ARM)/config.o
	$(CC_ARM) $(C_WARN) -O2 $(FW_DEFS) -D_GNU_SOURCE $(INC_COMMON) -c src/httpd.c -o $(BUILD_ARM)/httpd.o
	$(CC_ARM) $(C_WARN) -O2 $(FW_DEFS) -D_GNU_SOURCE $(INC_COMMON) -c src/ota.c -o $(BUILD_ARM)/ota.o
	$(CC_ARM) $(C_WARN) -O2 $(FW_DEFS) -D_GNU_SOURCE $(INC_COMMON) -c src/msp_uart.c -o $(BUILD_ARM)/msp_uart.o
	$(CC_ARM) $(C_WARN) -O2 $(FW_DEFS) -D_GNU_SOURCE $(INC_COMMON) -c src/supervisor_logic.c -o $(BUILD_ARM)/supervisor_logic.o
	$(CC_ARM) $(C_WARN) -O2 $(FW_DEFS) -D_GNU_SOURCE $(INC_COMMON) -c src/tx_worker.c -o $(BUILD_ARM)/tx_worker.o
	$(CC_ARM) $(C_WARN) -O2 $(FW_DEFS) -D_GNU_SOURCE $(INC_COMMON) -c src/main.c -o $(BUILD_ARM)/main.o
	$(CC_ARM) -std=c11 -O2 -D_GNU_SOURCE $(INC_COMMON) -c $(WAYBEAM_DIR)/lib/cJSON.c -o $(BUILD_ARM)/cJSON.o
	$(CC_ARM) -std=c11 -O2 -D_GNU_SOURCE $(INC_COMMON) -c $(WAYBEAM_DIR)/src/venc_frame_ring.c -o $(BUILD_ARM)/venc_frame_ring.o
	$(CC_ARM) -std=c11 -O2 -D_GNU_SOURCE $(INC_COMMON) -c $(WAYBEAM_DIR)/src/h26x_util.c -o $(BUILD_ARM)/h26x_util.o
	$(CC_ARM) $(C_WARN) -O3 $(INC_COMMON) -c $(FALCON_LINK_DIR)/src/crc16.c -o $(BUILD_ARM)/crc16.o
	$(CC_ARM) $(C_WARN) -O3 $(INC_COMMON) -c $(FALCON_LINK_DIR)/src/rs_gf256.c -o $(BUILD_ARM)/rs_gf256.o
	$(CC_ARM) $(C_WARN) -O3 $(INC_COMMON) -c $(FALCON_LINK_DIR)/src/falcon_link.c -o $(BUILD_ARM)/falcon_link.o
	$(CXX_ARM) $(CXX_WARN) -O2 -DDEVOURER_HAVE_JAGUAR1=1 -DDEVOURER_LOG_MAX_LEVEL=DEVOURER_LL_INFO \
		-Isrc -I$(DEVOURER_DIR)/src -I$(DEVOURER_DIR)/hal -I$(SYSROOT_ARM)/include \
		-c src/radio_devourer.cpp -o $(BUILD_ARM)/radio_devourer.o
	$(CXX_ARM) -O2 -o $(OUT_DIR)/falcon-air \
		$(BUILD_ARM)/config.o $(BUILD_ARM)/httpd.o $(BUILD_ARM)/ota.o $(BUILD_ARM)/msp_uart.o \
		$(BUILD_ARM)/supervisor_logic.o $(BUILD_ARM)/tx_worker.o $(BUILD_ARM)/main.o \
		$(BUILD_ARM)/cJSON.o $(BUILD_ARM)/venc_frame_ring.o $(BUILD_ARM)/h26x_util.o \
		$(BUILD_ARM)/crc16.o $(BUILD_ARM)/rs_gf256.o $(BUILD_ARM)/falcon_link.o \
		$(BUILD_ARM)/radio_devourer.o \
		$(DEVOURER_BUILD)/libdevourer.a \
		$(SYSROOT_ARM)/lib/libusb-1.0.a \
		-static-libstdc++ -static-libgcc -lpthread -lrt
	$(STRIP_ARM) $(OUT_DIR)/falcon-air

arm-afpacket: $(BUILD_ARM)
	$(CC_ARM) $(C_WARN) -O2 $(FW_DEFS) -D_GNU_SOURCE $(INC_COMMON) -c src/config.c -o $(BUILD_ARM)/config.o
	$(CC_ARM) $(C_WARN) -O2 $(FW_DEFS) -D_GNU_SOURCE $(INC_COMMON) -c src/httpd.c -o $(BUILD_ARM)/httpd.o
	$(CC_ARM) $(C_WARN) -O2 $(FW_DEFS) -D_GNU_SOURCE $(INC_COMMON) -c src/ota.c -o $(BUILD_ARM)/ota.o
	$(CC_ARM) $(C_WARN) -O2 $(FW_DEFS) -D_GNU_SOURCE $(INC_COMMON) -c src/msp_uart.c -o $(BUILD_ARM)/msp_uart.o
	$(CC_ARM) $(C_WARN) -O2 $(FW_DEFS) -D_GNU_SOURCE $(INC_COMMON) -c src/supervisor_logic.c -o $(BUILD_ARM)/supervisor_logic.o
	$(CC_ARM) $(C_WARN) -O2 $(FW_DEFS) -D_GNU_SOURCE $(INC_COMMON) -c src/tx_worker.c -o $(BUILD_ARM)/tx_worker.o
	$(CC_ARM) $(C_WARN) -O2 $(FW_DEFS) -D_GNU_SOURCE $(INC_COMMON) -c src/main.c -o $(BUILD_ARM)/main.o
	$(CC_ARM) -std=c11 -O2 -D_GNU_SOURCE $(INC_COMMON) -c $(WAYBEAM_DIR)/lib/cJSON.c -o $(BUILD_ARM)/cJSON.o
	$(CC_ARM) -std=c11 -O2 -D_GNU_SOURCE $(INC_COMMON) -c $(WAYBEAM_DIR)/src/venc_frame_ring.c -o $(BUILD_ARM)/venc_frame_ring.o
	$(CC_ARM) -std=c11 -O2 -D_GNU_SOURCE $(INC_COMMON) -c $(WAYBEAM_DIR)/src/h26x_util.c -o $(BUILD_ARM)/h26x_util.o
	$(CC_ARM) $(C_WARN) -O3 $(INC_COMMON) -c $(FALCON_LINK_DIR)/src/crc16.c -o $(BUILD_ARM)/crc16.o
	$(CC_ARM) $(C_WARN) -O3 $(INC_COMMON) -c $(FALCON_LINK_DIR)/src/rs_gf256.c -o $(BUILD_ARM)/rs_gf256.o
	$(CC_ARM) $(C_WARN) -O3 $(INC_COMMON) -c $(FALCON_LINK_DIR)/src/falcon_link.c -o $(BUILD_ARM)/falcon_link.o
	$(CC_ARM) $(C_WARN) -O2 $(FW_DEFS) -D_GNU_SOURCE -DFALCON_TX_AF_PACKET=1 $(INC_COMMON) \
		-c src/radio_af_packet.c -o $(BUILD_ARM)/radio_af_packet.o
	$(CC_ARM) -O2 -o $(OUT_DIR)/falcon-air-afpacket \
		$(BUILD_ARM)/config.o $(BUILD_ARM)/httpd.o $(BUILD_ARM)/ota.o $(BUILD_ARM)/msp_uart.o \
		$(BUILD_ARM)/supervisor_logic.o $(BUILD_ARM)/tx_worker.o $(BUILD_ARM)/main.o \
		$(BUILD_ARM)/cJSON.o $(BUILD_ARM)/venc_frame_ring.o $(BUILD_ARM)/h26x_util.o \
		$(BUILD_ARM)/crc16.o $(BUILD_ARM)/rs_gf256.o $(BUILD_ARM)/falcon_link.o \
		$(BUILD_ARM)/radio_af_packet.o \
		-static-libgcc -lpthread -lrt
	$(STRIP_ARM) $(OUT_DIR)/falcon-air-afpacket

arm-shim: $(BUILD_ARM)
	$(CC_ARM) -Wall -Wextra -Werror -O2 -fPIC -shared src/tmp_cfg_shim.c -o $(OUT_DIR)/libfalcon_tmpcfg.so -ldl
	$(STRIP_ARM) $(OUT_DIR)/libfalcon_tmpcfg.so

clean:
	rm -rf $(BUILD_ARM) test_supervisor_config

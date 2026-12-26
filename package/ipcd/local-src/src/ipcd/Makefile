# Makefile — ipcd (IP Cam Daemon)
#
# Builds the single ipcd binary by compiling all sources in src/ and
# linking the Anyka SDK shared libraries.
#
# Web assets (web/*.html) are converted to C arrays under
# src/web_blobs/ via scripts/bin2c.sh during build. Edit web/*.html
# directly; `make` re-embeds them.
#
# Cross-compile env (override on the command line):
#   TOOLCHAIN  path with arm-anyka...-gcc           (default: ./anyka_uclibc_gcc/bin)
#   LIB_DIR    path with libapp_video.so etc.       (default: ./lib)
#
# Examples:
#   make
#   make TOOLCHAIN=/opt/anyka/bin LIB_DIR=/opt/anyka/lib
#   make clean
#   make syntax       (host syntax check, no Anyka libs needed)
#   make deploy DEPLOY_DIR=/mnt/sdcard/ipcd/bin

# -------------------------------------------------------------------
# Default goal — `make` with no args runs `make all`.
# This must come before any other target; otherwise the first rule
# Make sees becomes the default. (Pattern rules don't count, but
# concrete rules like $(BLOB_DIR): would.)
# -------------------------------------------------------------------
.DEFAULT_GOAL := all

# -------------------------------------------------------------------
# Toolchain
# -------------------------------------------------------------------
TOOLCHAIN ?= ./anyka_uclibc_gcc/bin
LIB_DIR   ?= ./lib

# Auto-detect cross GCC; override via the environment if needed.
CROSS_GCC ?= $(firstword $(wildcard $(TOOLCHAIN)/arm-anykav*-linux-uclibcgnueabi-gcc))
ifeq ($(CROSS_GCC),)
CROSS_GCC := $(firstword $(wildcard $(TOOLCHAIN)/arm-*-linux-uclibcgnueabi-gcc))
endif
ifeq ($(CROSS_GCC),)
CROSS_GCC := arm-linux-gnueabi-gcc
endif

CC      := $(CROSS_GCC)
STRIP   := $(patsubst %-gcc,%-strip,$(CROSS_GCC))

# -------------------------------------------------------------------
# Compile flags
# -------------------------------------------------------------------
INC      := -Iinclude -Isrc

# mbedTLS (TLS client for Telegram / future SMTP, HTTPS webhooks, MQTTS).
# Point MBEDTLS_DIR at a cross-built mbedTLS 3.6 tree (containing include/ and
# library/lib*.a). See docs/02-building.md. Unused TLS code is dropped at link
# time by --gc-sections, so the binary only grows by the client path (~270 KB).
MBEDTLS_DIR ?=
ifneq ($(MBEDTLS_DIR),)
INC        += -I$(MBEDTLS_DIR)/include
# Static libs live in library/ in a manual mbedTLS build tree, or in lib/ when
# MBEDTLS_DIR points at a Buildroot staging/usr. Accept either.
MBEDTLS_LIBDIR := $(firstword $(wildcard $(MBEDTLS_DIR)/library) $(wildcard $(MBEDTLS_DIR)/lib) $(MBEDTLS_DIR)/library)
MBEDTLS_LIBS := -L$(MBEDTLS_LIBDIR) -lmbedtls -lmbedx509 -lmbedcrypto
endif

CFLAGS   := -Os -Wall -Wextra -std=gnu99 \
            -ffunction-sections -fdata-sections \
            -Wno-format-truncation \
            -D_GNU_SOURCE $(INC) $(EXTRA_CFLAGS)

# -------------------------------------------------------------------
# Link flags
#
# The Anyka SDK has *circular* dependencies between its shared libs
# (libplat_vqe needs symbols from libplat_thread, which calls back
# into libplat_osal, which calls back into libplat_log, etc). We
# wrap them in --start-group/--end-group so ld iterates until all
# undefined references resolve, instead of bailing on first miss.
#
# -ldl/-lm/-lrt are pulled in by some of the SDK libs at runtime via
# dlopen + math + clock_gettime; safer to list them explicitly.
#
# -rpath /usr/lib mirrors what main.sh exports as LD_LIBRARY_PATH on
# the camera, so a manual ./ipcd invocation finds the .so files even
# without the env var.
# -------------------------------------------------------------------
# Vendor SDK libraries to link. Overridable per board: the GC1 (AK3918EV330)
# SDK keeps the video/audio encoders in libakv_encode / libapp_aenc_ex, while
# the GC3 (AK3918AV130, SDK V3.4.x) moved the same ak_venc_* / ak_aenc_* symbols
# into libmpi_venc / libmpi_aenc and dropped those two libs. Same symbol names,
# different packaging — so a board build only swaps this list.
VENDOR_LIBS ?= -lapp_video -lmpi_venc -lplat_vi \
               -lapp_osd_ex -lmpi_osd \
               -lakv_encode -lapp_mem_ex \
               -lplat_vpss -lplat_isp_sdk -lplat_vqe \
               -lplat_mem -lplat_thread -lplat_osal \
               -lplat_log -lplat_dbg -lplat_common \
               -lplat_timer -lakmedia -lakaudiofilter \
               -lplat_ao -lmpi_adec -lapp_aenc_ex \
               -lplat_ai -lmpi_aenc \
               -lakaudiocodec

LDFLAGS  := -L$(LIB_DIR) \
            -Wl,--start-group \
               $(VENDOR_LIBS) \
            -Wl,--end-group \
            $(MBEDTLS_LIBS) \
            -lpthread -ldl -lm -lrt \
            -Wl,--gc-sections \
            -Wl,-rpath,/usr/lib \
            -Wl,-rpath-link,$(LIB_DIR)

# -------------------------------------------------------------------
# Sources
# -------------------------------------------------------------------
SRC_DIR    := src
WEB_DIR    := web
BLOB_DIR   := src/web_blobs
BIN2C      := scripts/bin2c.sh

C_SOURCES := \
    $(SRC_DIR)/main.c           \
    $(SRC_DIR)/wifi_cfg.c       \
    $(SRC_DIR)/wifi_ctrl.c      \
    $(SRC_DIR)/button.c         \
    $(SRC_DIR)/dns_spoof.c      \
    $(SRC_DIR)/led.c            \
    $(SRC_DIR)/timesync.c       \
    $(SRC_DIR)/http_srv.c       \
    $(SRC_DIR)/web_assets.c     \
    $(SRC_DIR)/cfgfile.c        \
    $(SRC_DIR)/auth.c           \
    $(SRC_DIR)/onvif.c          \
    $(SRC_DIR)/onvif_auth.c     \
    $(SRC_DIR)/onvif_wsd.c      \
    $(SRC_DIR)/onvif_events.c   \
    $(SRC_DIR)/motion_notify.c  \
    $(SRC_DIR)/snapshot.c       \
    $(SRC_DIR)/audio_out.c      \
    $(SRC_DIR)/audio_in.c       \
    $(SRC_DIR)/stats.c          \
    $(SRC_DIR)/ir.c             \
    $(SRC_DIR)/isp_ctl.c        \
    $(SRC_DIR)/mask.c           \
    $(SRC_DIR)/osd.c            \
    $(SRC_DIR)/cap_pipeline.c   \
    $(SRC_DIR)/rtsp_server.c    \
    $(SRC_DIR)/onvif_ptz.c      \
    $(SRC_DIR)/ptz_motor.c      \
    $(SRC_DIR)/tls_client.c      \
    $(SRC_DIR)/ts_mux.c          \
    $(SRC_DIR)/recorder.c        \
    $(SRC_DIR)/nas.c          \
    $(SRC_DIR)/jsonesc.c

OBJS := $(C_SOURCES:.c=.o)

WEB_FILES := $(wildcard $(WEB_DIR)/*.html)
WEB_BLOBS := $(patsubst $(WEB_DIR)/%.html,$(BLOB_DIR)/%_html.h,$(WEB_FILES))

# -------------------------------------------------------------------
# Top-level targets
# -------------------------------------------------------------------
all: ipcd

ipcd: $(WEB_BLOBS) $(OBJS)
	$(CC) $(CFLAGS) -o $@ $(OBJS) $(LDFLAGS)
	-$(STRIP) $@ 2>/dev/null || true
	@size $@ 2>/dev/null || true

clean:
	rm -f $(OBJS) ipcd
	rm -rf $(BLOB_DIR)

# -------------------------------------------------------------------
# Pattern rules
# -------------------------------------------------------------------
$(BLOB_DIR):
	mkdir -p $@

# bin2c symbol naming: web/index.html -> "index_html"
$(BLOB_DIR)/%_html.h: $(WEB_DIR)/%.html | $(BLOB_DIR)
	@echo "  EMBED  $<"
	@$(BIN2C) $*_html $< $@

# web_assets.c #includes the blob headers, so it has to wait for them.
$(SRC_DIR)/web_assets.o: $(WEB_BLOBS)

%.o: %.c include/ipcd.h
	$(CC) $(CFLAGS) -c -o $@ $<

# -------------------------------------------------------------------
# Convenience targets
# -------------------------------------------------------------------
DEPLOY_DIR ?= /tmp/sdcard/ipcd/bin
deploy: ipcd
	mkdir -p $(DEPLOY_DIR)
	cp ipcd $(DEPLOY_DIR)/

# Host syntax check — useful for catching include / signature issues
# without needing the cross toolchain or the Anyka libs. SDK calls
# remain undefined; we only check parsing + our internal API surface.
syntax: $(WEB_BLOBS)
	@for f in $(C_SOURCES); do \
	    echo "  SYN    $$f"; \
	    gcc $(INC) -fsyntax-only -Wall -Wextra -std=gnu99 -D_GNU_SOURCE $$f \
	        || exit 1; \
	done

.PHONY: all clean deploy syntax

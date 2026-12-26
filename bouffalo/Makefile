PORT_ROOT := $(realpath $(dir $(lastword $(MAKEFILE_LIST))))
ifneq ($(wildcard $(PORT_ROOT)/../esp32/components/noise_core/src/ClientSession.cpp),)
PORT_WORKSPACE := $(abspath $(PORT_ROOT)/../..)
MUSE_SDK_ROOT ?= $(abspath $(PORT_ROOT)/..)
else
PORT_WORKSPACE := $(abspath $(PORT_ROOT)/..)
MUSE_SDK_ROOT ?= $(PORT_WORKSPACE)/muse-gadget-sdk
endif
SDK_DEMO_PATH ?= $(PORT_ROOT)
BL_SDK_BASE ?= $(PORT_WORKSPACE)/bouffalo_sdk_public
export BL_SDK_BASE MUSE_SDK_ROOT
COEX_DUAL_ANT_VALIDATION ?= OFF
export COEX_DUAL_ANT_VALIDATION
.NOTPARALLEL:
include $(BL_SDK_BASE)/project.build

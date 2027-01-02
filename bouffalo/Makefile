PORT_ROOT := $(realpath $(dir $(lastword $(MAKEFILE_LIST))))
PORT_WORKSPACE := $(abspath $(PORT_ROOT)/../..)
SDK_DEMO_PATH ?= $(PORT_ROOT)
BL_SDK_BASE ?= $(PORT_WORKSPACE)/bouffalo_sdk_public
export BL_SDK_BASE
COEX_DUAL_ANT_VALIDATION ?= OFF
export COEX_DUAL_ANT_VALIDATION
.NOTPARALLEL:
include $(BL_SDK_BASE)/project.build

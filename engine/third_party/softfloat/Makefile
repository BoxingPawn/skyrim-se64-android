SFROOT := $(dir $(abspath $(lastword $(MAKEFILE_LIST))))
SOURCE_DIR := $(SFROOT)source
include $(SFROOT)upstream.mk
C_INCLUDES = -I$(SFROOT) -I$(SOURCE_DIR)/$(SPECIALIZE_TYPE) -I$(SOURCE_DIR)/include
COMPILE_C = $(CC) -c -std=gnu11 -Werror-implicit-function-declaration -DSOFTFLOAT_FAST_INT64 -DTHREAD_LOCAL=_Thread_local $(SOFTFLOAT_OPTS) $(C_INCLUDES) $(CFLAGS) -o $@
MAKELIB = $(AR) crs $@
vpath platform.h $(SFROOT)

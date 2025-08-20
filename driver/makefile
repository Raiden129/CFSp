# NetQoS Driver Makefile
# Build script for Windows Driver Kit

TARGETNAME = NetQoSDriver
TARGETTYPE = DRIVER

KMDF_VERSION_MAJOR = 1
KMDF_VERSION_MINOR = 15

SOURCES = main.c \
                  wfp_callout.c \
                  flow_manager.c \
                  fq_codel.c \
                  cobalt.c \
                  token_bucket.c \
                  ioctl_handler.c \
                  device.c \
                  queue.c \
                  statistics.c \
                  hash_table.c \
                  lwf_miniport.c \
                  lockfree_ring.c \
                  percpu_processing.c \
                  offload_fairness.c \
                  etw_events.c \
                  anticheat_detection.c \
                  hqfq_scheduler.c \
                  dual_queue_l4s.c \
                  autorate_ingress.c \
                  hardware_offload.c \
                  virtual_miniport.c

INCLUDES = $(INCLUDES);$(DDK_INC_PATH)

TARGETLIBS = $(DDK_LIB_PATH)\wdf01000.lib \
             $(DDK_LIB_PATH)\ntstrsafe.lib \
             $(DDK_LIB_PATH)\fwpkclnt.lib \
             $(DDK_LIB_PATH)\ndis.lib

C_DEFINES = $(C_DEFINES) -DPOOL_NX_OPTIN=1

MSC_WARNING_LEVEL = /W4 /WX

# Enable runtime checks for debug builds
!if "$(DDKBUILDENV)" == "chk"
C_DEFINES = $(C_DEFINES) -DDBG=1
!endif

# Build commands:
# build -cZ         # Clean and build
# build -c          # Clean only
# build             # Build only

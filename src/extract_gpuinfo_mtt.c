/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 The NVTOP Contributors
 */

#include "nvtop/common.h"
#include "nvtop/extract_gpuinfo_common.h"

#include <dlfcn.h>
#include <errno.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* MTML ABI transcribed from the MUSA SDK 5.2.0 mtml.h. Keep these independent
 * of the SDK so builds do not require the Moore Threads development packages:
 * libmtml.so is loaded at runtime, like the other vendor management libraries. */
typedef enum {
  MTML_SUCCESS = 0,
  MTML_ERROR_DRIVER_NOT_LOADED,
  MTML_ERROR_DRIVER_FAILURE,
  MTML_ERROR_INVALID_ARGUMENT,
  MTML_ERROR_NOT_SUPPORTED,
  MTML_ERROR_NO_PERMISSION,
  MTML_ERROR_INSUFFICIENT_SIZE,
  MTML_ERROR_NOT_FOUND,
  MTML_ERROR_INSUFFICIENT_MEMORY,
  MTML_ERROR_DRIVER_TOO_OLD,
  MTML_ERROR_DRIVER_TOO_NEW,
  MTML_ERROR_TIMEOUT,
  MTML_ERROR_RESOURCE_IS_BUSY,
  MTML_ERROR_UNKNOWN = 999
} MtmlReturn;

typedef enum {
  MTML_MEM_TYPE_LPDDR4 = 0,
  MTML_MEM_TYPE_GDDR6,
} MtmlMemoryType;

typedef struct MtmlLibrary MtmlLibrary;
typedef struct MtmlSystem MtmlSystem;
typedef struct MtmlDevice MtmlDevice;
typedef struct MtmlGpu MtmlGpu;
typedef struct MtmlMemory MtmlMemory;
typedef struct MtmlVpu MtmlVpu;

typedef struct {
  char sbdf[32];
  unsigned int segment;
  unsigned int bus;
  unsigned int device;
  unsigned int pciDeviceId;
  unsigned int pciSubsystemId;
  unsigned int busWidth;
  float pciMaxSpeed;
  float pciCurSpeed;
  unsigned int pciMaxWidth;
  unsigned int pciCurWidth;
  unsigned int pciMaxGen;
  unsigned int pciCurGen;
  int rsvd[6];
} MtmlPciInfo;

typedef struct {
  unsigned int util;
  unsigned int period;
  unsigned int encUtil;
  unsigned int decUtil;
  int rsvd[2];
} MtmlCodecUtil;

/* Entry of mtmlDeviceGetProcessMemoryUsages(). The library exchanges 32-byte
 * entries; the PID and the GPU memory of the process are the fields used. */
typedef struct {
  unsigned int pid;
  unsigned int reserved0;
  unsigned long long usedGpuMemory;
  unsigned int reserved1[4];
} MtmlProcessMemoryUsage;

/* Result of mtmlDeviceGetPcieBandWidthData() for an active PCIe perf session.
 * Both rates are in KB/s and cover the time between the two timestamps. */
typedef struct {
  unsigned long long tx;
  unsigned long long rx;
  unsigned long long window_start_ns;
  unsigned long long window_end_ns;
} MtmlPcieBandWidthData;

/* MtLink specification: version = 10000 * major + 100 * minor + patch. */
typedef struct {
  unsigned int version;
  unsigned int bandWidth; // Bandwidth per link in GB/s
  unsigned int linkNum;   // Maximum number of supported links
  unsigned int rsvd[4];
} MtmlMtLinkSpec;

/* Possible states of an MtLink connection. */
typedef enum {
  MTML_MTLINK_STATE_DOWN = 0,
  MTML_MTLINK_STATE_UP,
  MTML_MTLINK_STATE_DOWNGRADE
} MtmlMtLinkState;

/* Result of mtmlDeviceGetMtLinkBandWidthData() for an active per-link perf
 * session. tx and rx are the bytes transferred during the returned window. */
typedef struct {
  unsigned long long tx;
  unsigned long long rx;
  unsigned long long window_start_ns;
  unsigned long long window_end_ns;
} MtmlMtLinkBandWidthData;

_Static_assert(sizeof(MtmlPciInfo) == 104, "unexpected MTML PCI info layout");
_Static_assert(sizeof(MtmlCodecUtil) == 24, "unexpected MTML codec utilization layout");
_Static_assert(sizeof(MtmlProcessMemoryUsage) == 32, "unexpected MTML process memory layout");
_Static_assert(sizeof(MtmlPcieBandWidthData) == 32, "unexpected MTML PCIe bandwidth layout");
_Static_assert(sizeof(MtmlMtLinkSpec) == 28, "unexpected MTML MtLink spec layout");
_Static_assert(sizeof(MtmlMtLinkBandWidthData) == 32, "unexpected MTML MtLink bandwidth layout");

/* Values of the temperature threshold query: shutdown, slowdown. */
enum {
  MTML_TEMPERATURE_THRESHOLD_SHUTDOWN = 0,
  MTML_TEMPERATURE_THRESHOLD_SLOWDOWN = 1,
};

static MtmlReturn (*mtmlLibraryInit)(MtmlLibrary **);
static MtmlReturn (*mtmlLibraryShutDown)(MtmlLibrary *);
static MtmlReturn (*mtmlLibraryCountDevice)(const MtmlLibrary *, unsigned int *);
static MtmlReturn (*mtmlLibraryInitDeviceByIndex)(const MtmlLibrary *, unsigned int, MtmlDevice **);
static MtmlReturn (*mtmlLibraryFreeDevice)(MtmlDevice *);
static const char *(*mtmlErrorString)(MtmlReturn);

static MtmlReturn (*mtmlDeviceGetName)(const MtmlDevice *, char *, unsigned int);
static MtmlReturn (*mtmlDeviceGetPciInfo)(const MtmlDevice *, MtmlPciInfo *);
static MtmlReturn (*mtmlDeviceGetPowerUsage)(const MtmlDevice *, unsigned int *);
static MtmlReturn (*mtmlDeviceGetPowerLimit)(const MtmlDevice *, unsigned int *);
static MtmlReturn (*mtmlDeviceGetEnforcedPowerLimit)(const MtmlDevice *, unsigned int *);
static MtmlReturn (*mtmlDeviceStartPciePerf)(const MtmlDevice *, unsigned int *);
static MtmlReturn (*mtmlDeviceStopPciePerf)(const MtmlDevice *, unsigned int);
static MtmlReturn (*mtmlDeviceGetPcieBandWidthData)(const MtmlDevice *, unsigned int,
                                                    MtmlPcieBandWidthData *);
static MtmlReturn (*mtmlDeviceGetMtLinkSpec)(const MtmlDevice *, MtmlMtLinkSpec *);
static MtmlReturn (*mtmlDeviceGetMtLinkState)(const MtmlDevice *, unsigned int, MtmlMtLinkState *);
static MtmlReturn (*mtmlDeviceStartMtLinkPerf)(const MtmlDevice *, unsigned int, unsigned int *);
static MtmlReturn (*mtmlDeviceStopMtLinkPerf)(const MtmlDevice *, unsigned int, unsigned int);
static MtmlReturn (*mtmlDeviceGetMtLinkBandWidthData)(const MtmlDevice *, unsigned int, unsigned int,
                                                      MtmlMtLinkBandWidthData *);
static MtmlReturn (*mtmlDeviceGetMtLinkErrorCounter)(const MtmlDevice *, unsigned int, unsigned int,
                                                      unsigned long long *);
static MtmlReturn (*mtmlDeviceCountGpuCores)(const MtmlDevice *, unsigned int *);
static MtmlReturn (*mtmlDeviceCountFan)(const MtmlDevice *, unsigned int *);
static MtmlReturn (*mtmlDeviceGetFanSpeed)(const MtmlDevice *, unsigned int, unsigned int *);
static MtmlReturn (*mtmlDeviceGetFanRpm)(const MtmlDevice *, unsigned int, unsigned int *);
static MtmlReturn (*mtmlDeviceCountProcessMemoryUsages)(const MtmlDevice *, unsigned int *);
static MtmlReturn (*mtmlDeviceGetProcessMemoryUsages)(const MtmlDevice *, unsigned int,
                                                       MtmlProcessMemoryUsage *);

static MtmlReturn (*mtmlDeviceInitGpu)(const MtmlDevice *, MtmlGpu **);
static MtmlReturn (*mtmlDeviceFreeGpu)(MtmlGpu *);
static MtmlReturn (*mtmlGpuGetUtilization)(const MtmlGpu *, unsigned int *);
static MtmlReturn (*mtmlGpuGetTemperature)(const MtmlGpu *, int *);
static MtmlReturn (*mtmlGpuGetClock)(const MtmlGpu *, unsigned int *);
static MtmlReturn (*mtmlGpuGetMaxClock)(const MtmlGpu *, unsigned int *);
static MtmlReturn (*mtmlGpuGetTemperatureThreshold)(const MtmlGpu *, int, int *);

static MtmlReturn (*mtmlDeviceInitMemory)(const MtmlDevice *, MtmlMemory **);
static MtmlReturn (*mtmlDeviceFreeMemory)(MtmlMemory *);
static MtmlReturn (*mtmlMemoryGetTotal)(const MtmlMemory *, unsigned long long *);
static MtmlReturn (*mtmlMemoryGetUsed)(const MtmlMemory *, unsigned long long *);
static MtmlReturn (*mtmlMemoryGetUtilization)(const MtmlMemory *, unsigned int *);
static MtmlReturn (*mtmlMemoryGetClock)(const MtmlMemory *, unsigned int *);
static MtmlReturn (*mtmlMemoryGetMaxClock)(const MtmlMemory *, unsigned int *);
static MtmlReturn (*mtmlMemoryGetTemperature)(const MtmlMemory *, int *);
static MtmlReturn (*mtmlMemoryGetType)(const MtmlMemory *, MtmlMemoryType *);

static MtmlReturn (*mtmlDeviceInitVpu)(const MtmlDevice *, MtmlVpu **);
static MtmlReturn (*mtmlDeviceFreeVpu)(MtmlVpu *);
static MtmlReturn (*mtmlVpuGetUtilization)(const MtmlVpu *, MtmlCodecUtil *);

/* Error counter types used by mtmlDeviceGetMtLinkErrorCounter(); gmi labels
 * them replay errors, recovery errors, framing errors and fec correction
 * count. Type 2 (framing) is not supported on the tested S5000 hardware. */
enum {
  MTT_MTLINK_ERROR_TYPE_REPLAY = 0,
  MTT_MTLINK_ERROR_TYPE_RECOVERY = 1,
  MTT_MTLINK_ERROR_TYPE_FEC = 5,
};
enum {
  MTT_MTLINK_ERROR_REPLAY = 0,
  MTT_MTLINK_ERROR_RECOVERY,
  MTT_MTLINK_ERROR_FEC,
  MTT_MTLINK_ERROR_SLOTS,
};

struct gpu_info_mtt {
  struct gpu_info base;
  MtmlDevice *device;
  MtmlGpu *gpu;
  MtmlMemory *memory;
  MtmlVpu *vpu; // NULL when the device has no usable VPU object
  unsigned int fan_count;
  unsigned int pcie_perf_id;
  bool pcie_perf_started;
  bool mtlink_supported;
  unsigned int mtlink_link_count;
  unsigned int mtlink_active_links;
  unsigned int mtlink_version;
  unsigned int *mtlink_perf_ids; // mtlink_link_count entries, UINT_MAX when not started
  bool *mtlink_active;           // mtlink_link_count entries, true for links up
  unsigned long long mtlink_error_baseline[MTT_MTLINK_ERROR_SLOTS];
  bool mtlink_error_baseline_valid[MTT_MTLINK_ERROR_SLOTS];
};

static struct gpu_info_mtt *mtt_devices;
static unsigned int mtt_device_count;
static MtmlLibrary *mtml_library;
static void *mtml_lib_handle;
static bool mtml_initialized;
static char mtt_error_buffer[256];
static const char *mtt_error = "MTML is not initialized";
static struct gpu_vendor gpu_vendor_mtt;

static void mtt_clear_symbols(void) {
#define CLEAR_SYMBOL(name) name = NULL
  CLEAR_SYMBOL(mtmlLibraryInit);
  CLEAR_SYMBOL(mtmlLibraryShutDown);
  CLEAR_SYMBOL(mtmlLibraryCountDevice);
  CLEAR_SYMBOL(mtmlLibraryInitDeviceByIndex);
  CLEAR_SYMBOL(mtmlLibraryFreeDevice);
  CLEAR_SYMBOL(mtmlErrorString);
  CLEAR_SYMBOL(mtmlDeviceGetName);
  CLEAR_SYMBOL(mtmlDeviceGetPciInfo);
  CLEAR_SYMBOL(mtmlDeviceGetPowerUsage);
  CLEAR_SYMBOL(mtmlDeviceGetPowerLimit);
  CLEAR_SYMBOL(mtmlDeviceGetEnforcedPowerLimit);
  CLEAR_SYMBOL(mtmlDeviceStartPciePerf);
  CLEAR_SYMBOL(mtmlDeviceStopPciePerf);
  CLEAR_SYMBOL(mtmlDeviceGetPcieBandWidthData);
  CLEAR_SYMBOL(mtmlDeviceGetMtLinkSpec);
  CLEAR_SYMBOL(mtmlDeviceGetMtLinkState);
  CLEAR_SYMBOL(mtmlDeviceStartMtLinkPerf);
  CLEAR_SYMBOL(mtmlDeviceStopMtLinkPerf);
  CLEAR_SYMBOL(mtmlDeviceGetMtLinkBandWidthData);
  CLEAR_SYMBOL(mtmlDeviceGetMtLinkErrorCounter);
  CLEAR_SYMBOL(mtmlDeviceCountGpuCores);
  CLEAR_SYMBOL(mtmlDeviceCountFan);
  CLEAR_SYMBOL(mtmlDeviceGetFanSpeed);
  CLEAR_SYMBOL(mtmlDeviceGetFanRpm);
  CLEAR_SYMBOL(mtmlDeviceCountProcessMemoryUsages);
  CLEAR_SYMBOL(mtmlDeviceGetProcessMemoryUsages);
  CLEAR_SYMBOL(mtmlDeviceInitGpu);
  CLEAR_SYMBOL(mtmlDeviceFreeGpu);
  CLEAR_SYMBOL(mtmlGpuGetUtilization);
  CLEAR_SYMBOL(mtmlGpuGetTemperature);
  CLEAR_SYMBOL(mtmlGpuGetClock);
  CLEAR_SYMBOL(mtmlGpuGetMaxClock);
  CLEAR_SYMBOL(mtmlGpuGetTemperatureThreshold);
  CLEAR_SYMBOL(mtmlDeviceInitMemory);
  CLEAR_SYMBOL(mtmlDeviceFreeMemory);
  CLEAR_SYMBOL(mtmlMemoryGetTotal);
  CLEAR_SYMBOL(mtmlMemoryGetUsed);
  CLEAR_SYMBOL(mtmlMemoryGetUtilization);
  CLEAR_SYMBOL(mtmlMemoryGetClock);
  CLEAR_SYMBOL(mtmlMemoryGetMaxClock);
  CLEAR_SYMBOL(mtmlMemoryGetTemperature);
  CLEAR_SYMBOL(mtmlMemoryGetType);
  CLEAR_SYMBOL(mtmlDeviceInitVpu);
  CLEAR_SYMBOL(mtmlDeviceFreeVpu);
  CLEAR_SYMBOL(mtmlVpuGetUtilization);
#undef CLEAR_SYMBOL
}

static void mtt_set_error(const char *message) {
  snprintf(mtt_error_buffer, sizeof(mtt_error_buffer), "%s", message);
  mtt_error = mtt_error_buffer;
}

static void mtt_set_error_detail(const char *message, const char *detail) {
  snprintf(mtt_error_buffer, sizeof(mtt_error_buffer), "%s: %s", message, detail);
  mtt_error = mtt_error_buffer;
}

static void mtt_set_mtml_error(MtmlReturn status, const char *message) {
  const char *detail = mtmlErrorString ? mtmlErrorString(status) : NULL;
  if (detail) {
    mtt_set_error_detail(message, detail);
  } else {
    snprintf(mtt_error_buffer, sizeof(mtt_error_buffer), "%s (MTML error %d)", message, (int)status);
    mtt_error = mtt_error_buffer;
  }
}

static void mtt_cleanup_devices(void) {
  if (!mtt_devices)
    return;
  for (unsigned int i = 0; i < mtt_device_count; ++i) {
    struct gpu_info_mtt *mtt = &mtt_devices[i];
    if (mtt->pcie_perf_started && mtt->device && mtmlDeviceStopPciePerf)
      mtmlDeviceStopPciePerf(mtt->device, mtt->pcie_perf_id);
    mtt->pcie_perf_started = false;
    if (mtt->mtlink_perf_ids && mtt->device && mtmlDeviceStopMtLinkPerf) {
      for (unsigned int link = 0; link < mtt->mtlink_link_count; ++link) {
        if (mtt->mtlink_perf_ids[link] != UINT_MAX)
          mtmlDeviceStopMtLinkPerf(mtt->device, link, mtt->mtlink_perf_ids[link]);
      }
    }
    free(mtt->mtlink_perf_ids);
    free(mtt->mtlink_active);
    mtt->mtlink_perf_ids = NULL;
    mtt->mtlink_active = NULL;
    mtt->mtlink_supported = false;
    mtt->mtlink_link_count = 0;
    mtt->mtlink_active_links = 0;
    if (mtt->vpu && mtmlDeviceFreeVpu)
      mtmlDeviceFreeVpu(mtt->vpu);
    if (mtt->memory && mtmlDeviceFreeMemory)
      mtmlDeviceFreeMemory(mtt->memory);
    if (mtt->gpu && mtmlDeviceFreeGpu)
      mtmlDeviceFreeGpu(mtt->gpu);
    if (mtt->device && mtmlLibraryFreeDevice)
      mtmlLibraryFreeDevice(mtt->device);
    mtt->vpu = NULL;
    mtt->memory = NULL;
    mtt->gpu = NULL;
    mtt->device = NULL;
  }
  free(mtt_devices);
  mtt_devices = NULL;
  mtt_device_count = 0;
}

static void mtt_shutdown(void) {
  mtt_cleanup_devices();
  if (mtml_initialized && mtmlLibraryShutDown && mtml_library)
    mtmlLibraryShutDown(mtml_library);
  mtml_initialized = false;
  mtml_library = NULL;
  if (mtml_lib_handle)
    dlclose(mtml_lib_handle);
  mtml_lib_handle = NULL;
  mtt_clear_symbols();
  if (!mtt_error)
    mtt_error = "MTML is not initialized";
}

static bool mtt_init(void) {
  if (mtml_initialized) {
    mtt_error = NULL;
    return true;
  }
  mtt_clear_symbols();
  const char *paths[] = {
      "libmtml.so",
      "libmtml.so.1",
      "/usr/lib/libmtml.so",
      "/usr/lib64/libmtml.so",
      "/usr/local/musa/lib/libmtml.so",
      "/usr/local/mthreads/lib/libmtml.so",
  };
  for (unsigned int i = 0; i < sizeof(paths) / sizeof(paths[0]) && !mtml_lib_handle; ++i)
    mtml_lib_handle = dlopen(paths[i], RTLD_LAZY | RTLD_LOCAL);
  if (!mtml_lib_handle) {
    const char *error = dlerror();
    mtt_set_error_detail("Could not load libmtml.so", error ? error : "unknown dynamic loader error");
    return false;
  }

#define LOAD_REQUIRED(name)                                                                        \
  do {                                                                                             \
    name = dlsym(mtml_lib_handle, #name);                                                          \
    if (!name) {                                                                                   \
      mtt_set_error("Missing required MTML entry point: " #name);                                  \
      mtt_shutdown();                                                                              \
      return false;                                                                                \
    }                                                                                              \
  } while (0)
  LOAD_REQUIRED(mtmlLibraryInit);
  LOAD_REQUIRED(mtmlLibraryShutDown);
  LOAD_REQUIRED(mtmlLibraryCountDevice);
  LOAD_REQUIRED(mtmlLibraryInitDeviceByIndex);
  LOAD_REQUIRED(mtmlLibraryFreeDevice);
  LOAD_REQUIRED(mtmlDeviceGetName);
  LOAD_REQUIRED(mtmlDeviceGetPciInfo);
  LOAD_REQUIRED(mtmlDeviceGetPowerUsage);
  LOAD_REQUIRED(mtmlDeviceInitGpu);
  LOAD_REQUIRED(mtmlDeviceFreeGpu);
  LOAD_REQUIRED(mtmlGpuGetUtilization);
  LOAD_REQUIRED(mtmlGpuGetTemperature);
  LOAD_REQUIRED(mtmlGpuGetClock);
  LOAD_REQUIRED(mtmlDeviceInitMemory);
  LOAD_REQUIRED(mtmlDeviceFreeMemory);
  LOAD_REQUIRED(mtmlMemoryGetTotal);
  LOAD_REQUIRED(mtmlMemoryGetUsed);
  LOAD_REQUIRED(mtmlMemoryGetUtilization);
  LOAD_REQUIRED(mtmlMemoryGetClock);
#undef LOAD_REQUIRED

#define LOAD_OPTIONAL(name) name = dlsym(mtml_lib_handle, #name)
  LOAD_OPTIONAL(mtmlErrorString);
  LOAD_OPTIONAL(mtmlDeviceGetPowerLimit);
  LOAD_OPTIONAL(mtmlDeviceGetEnforcedPowerLimit);
  LOAD_OPTIONAL(mtmlDeviceStartPciePerf);
  LOAD_OPTIONAL(mtmlDeviceStopPciePerf);
  LOAD_OPTIONAL(mtmlDeviceGetPcieBandWidthData);
  if (!mtmlDeviceStartPciePerf || !mtmlDeviceStopPciePerf || !mtmlDeviceGetPcieBandWidthData) {
    mtmlDeviceStartPciePerf = NULL;
    mtmlDeviceStopPciePerf = NULL;
    mtmlDeviceGetPcieBandWidthData = NULL;
  }
  LOAD_OPTIONAL(mtmlDeviceGetMtLinkSpec);
  LOAD_OPTIONAL(mtmlDeviceGetMtLinkState);
  LOAD_OPTIONAL(mtmlDeviceStartMtLinkPerf);
  LOAD_OPTIONAL(mtmlDeviceStopMtLinkPerf);
  LOAD_OPTIONAL(mtmlDeviceGetMtLinkBandWidthData);
  LOAD_OPTIONAL(mtmlDeviceGetMtLinkErrorCounter);
  if (!mtmlDeviceStartMtLinkPerf || !mtmlDeviceStopMtLinkPerf || !mtmlDeviceGetMtLinkBandWidthData) {
    mtmlDeviceStartMtLinkPerf = NULL;
    mtmlDeviceStopMtLinkPerf = NULL;
    mtmlDeviceGetMtLinkBandWidthData = NULL;
  }
  LOAD_OPTIONAL(mtmlDeviceCountGpuCores);
  LOAD_OPTIONAL(mtmlDeviceCountFan);
  LOAD_OPTIONAL(mtmlDeviceGetFanSpeed);
  LOAD_OPTIONAL(mtmlDeviceGetFanRpm);
  LOAD_OPTIONAL(mtmlDeviceCountProcessMemoryUsages);
  LOAD_OPTIONAL(mtmlDeviceGetProcessMemoryUsages);
  LOAD_OPTIONAL(mtmlGpuGetMaxClock);
  LOAD_OPTIONAL(mtmlGpuGetTemperatureThreshold);
  LOAD_OPTIONAL(mtmlMemoryGetMaxClock);
  LOAD_OPTIONAL(mtmlMemoryGetTemperature);
  LOAD_OPTIONAL(mtmlMemoryGetType);
  LOAD_OPTIONAL(mtmlDeviceInitVpu);
  LOAD_OPTIONAL(mtmlDeviceFreeVpu);
  LOAD_OPTIONAL(mtmlVpuGetUtilization);
#undef LOAD_OPTIONAL

  MtmlReturn status = mtmlLibraryInit(&mtml_library);
  if (status != MTML_SUCCESS) {
    mtt_set_mtml_error(status, "MTML initialization failed");
    mtt_shutdown();
    return false;
  }
  mtml_initialized = true;
  mtt_error = NULL;
  return true;
}

static const char *mtt_last_error(void) {
  return mtt_error ? mtt_error : "An unanticipated error occurred while accessing Moore Threads GPU information";
}

static void mtt_format_pdev(const MtmlPciInfo *pci, unsigned int ordinal, char *pdev, size_t size) {
  char sbdf[sizeof(pci->sbdf) + 1];
  memcpy(sbdf, pci->sbdf, sizeof(pci->sbdf));
  sbdf[sizeof(pci->sbdf)] = '\0';
  unsigned int domain, bus, slot, function;
  if (sscanf(sbdf, "%x:%x:%x.%x", &domain, &bus, &slot, &function) == 4 && domain <= 0xffff && bus <= 0xff &&
      slot <= 0x1f && function <= 7) {
    snprintf(pdev, size, "%04x:%02x:%02x.%x", domain, bus, slot, function);
  } else if (pci->segment <= 0xffff && pci->bus <= 0xff && pci->device <= 0x1f) {
    snprintf(pdev, size, "%04x:%02x:%02x.0", pci->segment, pci->bus, pci->device);
  } else {
    snprintf(pdev, size, "mtt-%u", ordinal);
  }
}

static void mtt_init_mtlink(struct gpu_info_mtt *mtt) {
  if (!mtmlDeviceGetMtLinkSpec || !mtmlDeviceGetMtLinkState)
    return;
  MtmlMtLinkSpec spec;
  memset(&spec, 0, sizeof(spec));
  if (mtmlDeviceGetMtLinkSpec(mtt->device, &spec) != MTML_SUCCESS)
    return;
  if (spec.linkNum == 0 || spec.linkNum > 4096)
    return;

  unsigned int *perf_ids = malloc(spec.linkNum * sizeof(*perf_ids));
  bool *active = calloc(spec.linkNum, sizeof(*active));
  if (!perf_ids || !active) {
    free(perf_ids);
    free(active);
    return;
  }
  for (unsigned int link = 0; link < spec.linkNum; ++link)
    perf_ids[link] = UINT_MAX;

  unsigned int active_links = 0;
  for (unsigned int link = 0; link < spec.linkNum; ++link) {
    MtmlMtLinkState state = MTML_MTLINK_STATE_DOWN;
    if (mtmlDeviceGetMtLinkState(mtt->device, link, &state) != MTML_SUCCESS)
      continue;
    if (state != MTML_MTLINK_STATE_UP && state != MTML_MTLINK_STATE_DOWNGRADE)
      continue;
    active[link] = true;
    ++active_links;
    if (mtmlDeviceStartMtLinkPerf) {
      unsigned int perf_id = 0;
      if (mtmlDeviceStartMtLinkPerf(mtt->device, link, &perf_id) == MTML_SUCCESS)
        perf_ids[link] = perf_id;
    }
  }

  mtt->mtlink_perf_ids = perf_ids;
  mtt->mtlink_active = active;
  mtt->mtlink_link_count = spec.linkNum;
  mtt->mtlink_active_links = active_links;
  if (spec.version >= 10000)
    mtt->mtlink_version = spec.version / 10000;
  else if (spec.version > 0)
    mtt->mtlink_version = spec.version;
  mtt->mtlink_supported = true;
}

static bool mtt_get_devices(struct list_head *devices, unsigned int *count) {
  *count = 0;
  if (!mtml_initialized) {
    mtt_set_error("MTML is not initialized");
    return false;
  }
  if (mtt_devices) {
    mtt_set_error("Moore Threads devices are already enumerated");
    return false;
  }
  unsigned int available = 0;
  MtmlReturn status = mtmlLibraryCountDevice(mtml_library, &available);
  if (status != MTML_SUCCESS) {
    mtt_set_mtml_error(status, "MTML device enumeration failed");
    return false;
  }
  if (!available)
    return true;
  mtt_devices = calloc(available, sizeof(*mtt_devices));
  if (!mtt_devices) {
    mtt_set_error_detail("Could not allocate Moore Threads devices", strerror(errno));
    return false;
  }
  /* Remember the whole slot count so a partially initialized array is cleaned
   * up by mtt_shutdown() as well. */
  mtt_device_count = available;

  for (unsigned int i = 0; i < available; ++i) {
    struct gpu_info_mtt *mtt = &mtt_devices[i];
    MtmlDevice *device = NULL;
    status = mtmlLibraryInitDeviceByIndex(mtml_library, i, &device);
    if (status != MTML_SUCCESS || !device)
      continue;
    mtt->device = device;

    MtmlGpu *gpu = NULL;
    status = mtmlDeviceInitGpu(device, &gpu);
    if (status != MTML_SUCCESS || !gpu) {
      mtmlLibraryFreeDevice(device);
      mtt->device = NULL;
      continue;
    }
    mtt->gpu = gpu;

    MtmlMemory *memory = NULL;
    status = mtmlDeviceInitMemory(device, &memory);
    if (status != MTML_SUCCESS || !memory) {
      mtmlDeviceFreeGpu(gpu);
      mtmlLibraryFreeDevice(device);
      mtt->gpu = NULL;
      mtt->device = NULL;
      continue;
    }
    mtt->memory = memory;

    if (mtmlDeviceInitVpu && mtmlDeviceFreeVpu) {
      MtmlVpu *vpu = NULL;
      if (mtmlDeviceInitVpu(device, &vpu) == MTML_SUCCESS && vpu)
        mtt->vpu = vpu;
    }

    if (mtmlDeviceStartPciePerf) {
      unsigned int perf_id = 0;
      if (mtmlDeviceStartPciePerf(device, &perf_id) == MTML_SUCCESS) {
        mtt->pcie_perf_id = perf_id;
        mtt->pcie_perf_started = true;
      }
    }
    mtt_init_mtlink(mtt);

    mtt->base.vendor = &gpu_vendor_mtt;
    MtmlPciInfo pci;
    memset(&pci, 0, sizeof(pci));
    if (mtmlDeviceGetPciInfo(device, &pci) == MTML_SUCCESS)
      mtt_format_pdev(&pci, i, mtt->base.pdev, sizeof(mtt->base.pdev));
    else
      snprintf(mtt->base.pdev, sizeof(mtt->base.pdev), "mtt-%u", i);
    list_add_tail(&mtt->base.list, devices);
    ++*count;
  }
  return true;
}

static void mtt_static_info(struct gpu_info *base) {
  struct gpu_info_mtt *mtt = container_of(base, struct gpu_info_mtt, base);
  struct gpuinfo_static_info *info = &base->static_info;
  RESET_ALL(info->valid);
  info->integrated_graphics = false;
  info->encode_decode_shared = false;
  info->mem_temp_sensor = false;

  char name[64] = {0};
  if (mtmlDeviceGetName(mtt->device, name, sizeof(name)) == MTML_SUCCESS && name[0]) {
    snprintf(info->device_name, sizeof(info->device_name), "%s", name);
  } else {
    snprintf(info->device_name, sizeof(info->device_name), "Moore Threads GPU");
  }
  SET_VALID(gpuinfo_device_name_valid, info->valid);

  MtmlPciInfo pci;
  memset(&pci, 0, sizeof(pci));
  if (mtmlDeviceGetPciInfo(mtt->device, &pci) == MTML_SUCCESS) {
    if (pci.pciMaxGen > 0 && pci.pciMaxGen <= 10)
      SET_GPUINFO_STATIC(info, max_pcie_gen, pci.pciMaxGen);
    if (pci.pciMaxWidth > 0 && pci.pciMaxWidth <= 64)
      SET_GPUINFO_STATIC(info, max_pcie_link_width, pci.pciMaxWidth);
  }

  if (mtmlDeviceCountGpuCores) {
    unsigned int cores = 0;
    if (mtmlDeviceCountGpuCores(mtt->device, &cores) == MTML_SUCCESS && cores > 0)
      SET_GPUINFO_STATIC(info, n_shared_cores, cores);
  }

  if (mtmlDeviceCountFan) {
    unsigned int fans = 0;
    if (mtmlDeviceCountFan(mtt->device, &fans) == MTML_SUCCESS)
      mtt->fan_count = fans;
  }

  if (mtmlGpuGetTemperatureThreshold) {
    int threshold = 0;
    if (mtmlGpuGetTemperatureThreshold(mtt->gpu, MTML_TEMPERATURE_THRESHOLD_SHUTDOWN, &threshold) == MTML_SUCCESS &&
        threshold > 0 && threshold < 200)
      SET_GPUINFO_STATIC(info, temperature_shutdown_threshold, (unsigned int)threshold);
    if (mtmlGpuGetTemperatureThreshold(mtt->gpu, MTML_TEMPERATURE_THRESHOLD_SLOWDOWN, &threshold) == MTML_SUCCESS &&
        threshold > 0 && threshold < 200)
      SET_GPUINFO_STATIC(info, temperature_slowdown_threshold, (unsigned int)threshold);
  }

  if (mtmlMemoryGetTemperature) {
    int memory_temp = 0;
    if (mtmlMemoryGetTemperature(mtt->memory, &memory_temp) == MTML_SUCCESS && memory_temp >= 0 && memory_temp < 200)
      info->mem_temp_sensor = true;
  }

  if (mtmlMemoryGetType) {
    MtmlMemoryType type = MTML_MEM_TYPE_LPDDR4;
    if (mtmlMemoryGetType(mtt->memory, &type) == MTML_SUCCESS) {
      if (type == MTML_MEM_TYPE_GDDR6) {
        snprintf(info->memory_type, sizeof(info->memory_type), "GDDR6");
        SET_VALID(gpuinfo_memory_type_valid, info->valid);
      } else if (type == MTML_MEM_TYPE_LPDDR4) {
        snprintf(info->memory_type, sizeof(info->memory_type), "LPDDR4");
        SET_VALID(gpuinfo_memory_type_valid, info->valid);
      }
    }
  }

  if (mtt->mtlink_supported) {
    SET_GPUINFO_STATIC(info, nvlink_link_count, mtt->mtlink_active_links);
    if (mtt->mtlink_version > 0)
      SET_GPUINFO_STATIC(info, nvlink_version, mtt->mtlink_version);
  }
}

static void mtt_dynamic_info(struct gpu_info *base) {
  struct gpu_info_mtt *mtt = container_of(base, struct gpu_info_mtt, base);
  struct gpuinfo_dynamic_info *info = &base->dynamic_info;
  RESET_ALL(info->valid);

  unsigned int value = 0;
  if (mtmlGpuGetUtilization(mtt->gpu, &value) == MTML_SUCCESS) {
    if (value > 100)
      value = 100;
    SET_GPUINFO_DYNAMIC(info, gpu_util_rate, value);
  }

  if (mtmlGpuGetClock(mtt->gpu, &value) == MTML_SUCCESS && value > 0)
    SET_GPUINFO_DYNAMIC(info, gpu_clock_speed, value);
  if (mtmlGpuGetMaxClock && mtmlGpuGetMaxClock(mtt->gpu, &value) == MTML_SUCCESS && value > 0)
    SET_GPUINFO_DYNAMIC(info, gpu_clock_speed_max, value);

  if (mtmlMemoryGetClock(mtt->memory, &value) == MTML_SUCCESS && value > 0)
    SET_GPUINFO_DYNAMIC(info, mem_clock_speed, value);
  if (mtmlMemoryGetMaxClock && mtmlMemoryGetMaxClock(mtt->memory, &value) == MTML_SUCCESS && value > 0)
    SET_GPUINFO_DYNAMIC(info, mem_clock_speed_max, value);

  unsigned long long total_memory = 0, used_memory = 0;
  bool has_total = mtmlMemoryGetTotal(mtt->memory, &total_memory) == MTML_SUCCESS && total_memory > 0;
  bool has_used = mtmlMemoryGetUsed(mtt->memory, &used_memory) == MTML_SUCCESS;
  if (has_total)
    SET_GPUINFO_DYNAMIC(info, total_memory, total_memory);
  if (has_used) {
    SET_GPUINFO_DYNAMIC(info, used_memory, used_memory);
    if (has_total && used_memory <= total_memory) {
      SET_GPUINFO_DYNAMIC(info, free_memory, total_memory - used_memory);
    }
  }
  if (mtmlMemoryGetUtilization(mtt->memory, &value) == MTML_SUCCESS && value <= 100) {
    SET_GPUINFO_DYNAMIC(info, mem_util_rate, value);
  } else if (has_total && has_used && used_memory <= total_memory) {
    SET_GPUINFO_DYNAMIC(info, mem_util_rate, (unsigned int)(100ULL * used_memory / total_memory));
  }

  int temp = 0;
  if (mtmlGpuGetTemperature(mtt->gpu, &temp) == MTML_SUCCESS && temp >= 0 && temp < 200)
    SET_GPUINFO_DYNAMIC(info, gpu_temp, (unsigned int)temp);
  if (base->static_info.mem_temp_sensor && mtmlMemoryGetTemperature &&
      mtmlMemoryGetTemperature(mtt->memory, &temp) == MTML_SUCCESS && temp >= 0 && temp < 200)
    SET_GPUINFO_DYNAMIC(info, mem_temp, (unsigned int)temp);

  if (mtmlDeviceGetPowerUsage(mtt->device, &value) == MTML_SUCCESS)
    SET_GPUINFO_DYNAMIC(info, power_draw, value);
  unsigned int power_max = 0;
  bool have_power_max = false;
  if (mtmlDeviceGetPowerLimit && mtmlDeviceGetPowerLimit(mtt->device, &power_max) == MTML_SUCCESS &&
      power_max > 0) {
    have_power_max = true;
  } else if (mtmlDeviceGetEnforcedPowerLimit &&
             mtmlDeviceGetEnforcedPowerLimit(mtt->device, &power_max) == MTML_SUCCESS && power_max > 0) {
    have_power_max = true;
  }
  if (have_power_max)
    SET_GPUINFO_DYNAMIC(info, power_draw_max, power_max);

  if (mtt->vpu && mtmlVpuGetUtilization) {
    MtmlCodecUtil codec;
    memset(&codec, 0, sizeof(codec));
    if (mtmlVpuGetUtilization(mtt->vpu, &codec) == MTML_SUCCESS) {
      if (codec.encUtil <= 100)
        SET_GPUINFO_DYNAMIC(info, encoder_rate, codec.encUtil);
      if (codec.decUtil <= 100)
        SET_GPUINFO_DYNAMIC(info, decoder_rate, codec.decUtil);
    }
  }

  if (mtt->fan_count > 0) {
    if (mtmlDeviceGetFanSpeed && mtmlDeviceGetFanSpeed(mtt->device, 0, &value) == MTML_SUCCESS)
      SET_GPUINFO_DYNAMIC(info, fan_speed, value);
    if (mtmlDeviceGetFanRpm && mtmlDeviceGetFanRpm(mtt->device, 0, &value) == MTML_SUCCESS)
      SET_GPUINFO_DYNAMIC(info, fan_rpm, value);
  }

  MtmlPciInfo pci;
  memset(&pci, 0, sizeof(pci));
  if (mtmlDeviceGetPciInfo(mtt->device, &pci) == MTML_SUCCESS) {
    if (pci.pciCurGen > 0 && pci.pciCurGen <= 10)
      SET_GPUINFO_DYNAMIC(info, pcie_link_gen, pci.pciCurGen);
    if (pci.pciCurWidth > 0 && pci.pciCurWidth <= 64)
      SET_GPUINFO_DYNAMIC(info, pcie_link_width, pci.pciCurWidth);
  }

  if (mtt->pcie_perf_started && mtmlDeviceGetPcieBandWidthData) {
    MtmlPcieBandWidthData bandwidth;
    memset(&bandwidth, 0, sizeof(bandwidth));
    if (mtmlDeviceGetPcieBandWidthData(mtt->device, mtt->pcie_perf_id, &bandwidth) == MTML_SUCCESS) {
      unsigned long long rx = bandwidth.rx > UINT_MAX ? UINT_MAX : bandwidth.rx;
      unsigned long long tx = bandwidth.tx > UINT_MAX ? UINT_MAX : bandwidth.tx;
      SET_GPUINFO_DYNAMIC(info, pcie_rx, (unsigned int)rx);
      SET_GPUINFO_DYNAMIC(info, pcie_tx, (unsigned int)tx);
    }
  }

  if (mtt->mtlink_perf_ids && mtmlDeviceGetMtLinkBandWidthData) {
    unsigned long long tx_kib = 0, rx_kib = 0;
    unsigned int started = 0, ok = 0;
    for (unsigned int link = 0; link < mtt->mtlink_link_count; ++link) {
      if (!mtt->mtlink_active || !mtt->mtlink_active[link])
        continue;
      unsigned int perf_id = mtt->mtlink_perf_ids[link];
      if (perf_id == UINT_MAX)
        continue;
      ++started;
      MtmlMtLinkBandWidthData bandwidth;
      memset(&bandwidth, 0, sizeof(bandwidth));
      if (mtmlDeviceGetMtLinkBandWidthData(mtt->device, link, perf_id, &bandwidth) != MTML_SUCCESS)
        continue;
      if (bandwidth.window_end_ns <= bandwidth.window_start_ns)
        continue;
      double window_s = ((double)(bandwidth.window_end_ns - bandwidth.window_start_ns)) / 1e9;
      tx_kib += (unsigned long long)((double)bandwidth.tx / (window_s * 1024.0));
      rx_kib += (unsigned long long)((double)bandwidth.rx / (window_s * 1024.0));
      ++ok;
    }
    if (started > 0 && ok == started) {
      SET_GPUINFO_DYNAMIC(info, nvlink_tx, tx_kib);
      SET_GPUINFO_DYNAMIC(info, nvlink_rx, rx_kib);
    }
  }

  if (mtmlDeviceGetMtLinkErrorCounter && mtt->mtlink_active && mtt->mtlink_active_links > 0) {
    static const unsigned int error_types[MTT_MTLINK_ERROR_SLOTS] = {
        MTT_MTLINK_ERROR_TYPE_REPLAY,
        MTT_MTLINK_ERROR_TYPE_RECOVERY,
        MTT_MTLINK_ERROR_TYPE_FEC,
    };
    for (unsigned int slot = 0; slot < MTT_MTLINK_ERROR_SLOTS; ++slot) {
      unsigned long long total = 0;
      unsigned int expected = 0, ok = 0;
      for (unsigned int link = 0; link < mtt->mtlink_link_count; ++link) {
        if (!mtt->mtlink_active[link])
          continue;
        ++expected;
        unsigned long long value = 0;
        if (mtmlDeviceGetMtLinkErrorCounter(mtt->device, link, error_types[slot], &value) == MTML_SUCCESS) {
          total += value;
          ++ok;
        }
      }
      if (expected == 0 || ok != expected)
        continue;
      if (!mtt->mtlink_error_baseline_valid[slot]) {
        mtt->mtlink_error_baseline[slot] = total;
        mtt->mtlink_error_baseline_valid[slot] = true;
      }
      unsigned long long delta =
          total >= mtt->mtlink_error_baseline[slot] ? total - mtt->mtlink_error_baseline[slot] : 0;
      if (slot == MTT_MTLINK_ERROR_REPLAY)
        SET_GPUINFO_DYNAMIC(info, nvlink_flit_errors, delta);
      else if (slot == MTT_MTLINK_ERROR_RECOVERY)
        SET_GPUINFO_DYNAMIC(info, nvlink_crc_errors, delta);
      else if (slot == MTT_MTLINK_ERROR_FEC)
        SET_GPUINFO_DYNAMIC(info, nvlink_ecc_errors, delta);
    }
  }
}

static void mtt_processes(struct gpu_info *base) {
  struct gpu_info_mtt *mtt = container_of(base, struct gpu_info_mtt, base);
  base->processes_count = 0;
  base->processes_query_succeeded = false;
  if (!mtmlDeviceCountProcessMemoryUsages || !mtmlDeviceGetProcessMemoryUsages)
    return;

  unsigned int count = 0;
  MtmlProcessMemoryUsage *usages = NULL;
  bool have_usages = false;
  /* Processes can appear between the size query and the data query. Bound the
   * retries so a continuously growing workload cannot stall the UI. */
  for (unsigned int attempt = 0; attempt < 4; ++attempt) {
    count = 0;
    if (mtmlDeviceCountProcessMemoryUsages(mtt->device, &count) != MTML_SUCCESS) {
      free(usages);
      return;
    }
    if (count == 0) {
      free(usages);
      base->processes_query_succeeded = true;
      return;
    }
    if (count > UINT_MAX / sizeof(MtmlProcessMemoryUsage)) {
      free(usages);
      return;
    }
    MtmlProcessMemoryUsage *next = realloc(usages, count * sizeof(*usages));
    if (!next) {
      free(usages);
      return;
    }
    usages = next;
    MtmlReturn status = mtmlDeviceGetProcessMemoryUsages(mtt->device, count, usages);
    if (status == MTML_ERROR_INSUFFICIENT_SIZE)
      continue;
    if (status != MTML_SUCCESS) {
      free(usages);
      return;
    }
    have_usages = true;
    break;
  }
  if (!have_usages) {
    free(usages);
    return;
  }

  if (count > base->processes_array_size) {
    if (count > UINT_MAX - COMMON_PROCESS_LINEAR_REALLOC_INC) {
      free(usages);
      return;
    }
    unsigned int new_size = count + COMMON_PROCESS_LINEAR_REALLOC_INC;
    struct gpu_process *processes = reallocarray(base->processes, new_size, sizeof(*processes));
    if (!processes) {
      free(usages);
      return;
    }
    base->processes = processes;
    base->processes_array_size = new_size;
  }

  unsigned int written = 0;
  for (unsigned int i = 0; i < count; ++i) {
    if (usages[i].pid == 0)
      continue;
    struct gpu_process *process = &base->processes[written];
    memset(process, 0, sizeof(*process));
    process->type = gpu_process_compute;
    process->pid = (pid_t)usages[i].pid;
    SET_GPUINFO_PROCESS(process, gpu_memory_usage, usages[i].usedGpuMemory);
    ++written;
  }
  base->processes_count = written;
  base->processes_query_succeeded = true;
  free(usages);
}

static struct gpu_vendor gpu_vendor_mtt = {
    .init = mtt_init,
    .shutdown = mtt_shutdown,
    .last_error_string = mtt_last_error,
    .get_device_handles = mtt_get_devices,
    .populate_static_info = mtt_static_info,
    .refresh_dynamic_info = mtt_dynamic_info,
    .refresh_running_processes = mtt_processes,
    .name = "Moore Threads",
    .processing_unit = gpu_processing_unit_gpu,
};

__attribute__((constructor)) static void register_mtt(void) { register_gpu_vendor(&gpu_vendor_mtt); }

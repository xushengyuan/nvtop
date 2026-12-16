/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <stddef.h>
#include <stdio.h>
#include <string.h>

/* Exercise the backend with deterministic MTML responses, without a driver. */
#include "../src/extract_gpuinfo_mtt.c"
void register_gpu_vendor(struct gpu_vendor *vendor) { (void)vendor; }

_Static_assert(sizeof(MtmlPciInfo) == 104, "unexpected MTML PCI info size");
_Static_assert(offsetof(MtmlPciInfo, pciCurGen) == 76, "unexpected MTML PCI info layout");
_Static_assert(sizeof(MtmlCodecUtil) == 24, "unexpected MTML codec utilization size");
_Static_assert(sizeof(MtmlProcessMemoryUsage) == 32, "unexpected MTML process memory size");

#define CHECK(condition)                                                                           \
  do {                                                                                             \
    if (!(condition)) {                                                                            \
      fprintf(stderr, "Failed at line %d: %s\n", __LINE__, #condition);                            \
      return 1;                                                                                    \
    }                                                                                              \
  } while (0)

static int library_token, device_token, gpu_token, memory_token, vpu_token;
static unsigned freed_devices, freed_gpus, freed_memories, freed_vpus, library_shutdowns;

static MtmlReturn fake_library_count_device(const MtmlLibrary *lib, unsigned int *count) {
  (void)lib;
  *count = 1;
  return MTML_SUCCESS;
}

static MtmlReturn fake_library_init_device(const MtmlLibrary *lib, unsigned int index, MtmlDevice **dev) {
  (void)lib;
  if (index != 0)
    return MTML_ERROR_NOT_FOUND;
  *dev = (MtmlDevice *)(void *)&device_token;
  return MTML_SUCCESS;
}

static MtmlReturn fake_library_free_device(MtmlDevice *dev) {
  CHECK(dev == (MtmlDevice *)(void *)&device_token);
  ++freed_devices;
  return MTML_SUCCESS;
}

static MtmlReturn fake_library_shutdown(MtmlLibrary *lib) {
  CHECK(lib == (MtmlLibrary *)(void *)&library_token);
  ++library_shutdowns;
  return MTML_SUCCESS;
}

static MtmlReturn fake_device_init_gpu(const MtmlDevice *dev, MtmlGpu **gpu) {
  if (dev != (MtmlDevice *)(void *)&device_token)
    return MTML_ERROR_INVALID_ARGUMENT;
  *gpu = (MtmlGpu *)(void *)&gpu_token;
  return MTML_SUCCESS;
}

static MtmlReturn fake_device_free_gpu(MtmlGpu *gpu) {
  CHECK(gpu == (MtmlGpu *)(void *)&gpu_token);
  ++freed_gpus;
  return MTML_SUCCESS;
}

static MtmlReturn fake_device_init_memory(const MtmlDevice *dev, MtmlMemory **mem) {
  if (dev != (MtmlDevice *)(void *)&device_token)
    return MTML_ERROR_INVALID_ARGUMENT;
  *mem = (MtmlMemory *)(void *)&memory_token;
  return MTML_SUCCESS;
}

static MtmlReturn fake_device_free_memory(MtmlMemory *mem) {
  CHECK(mem == (MtmlMemory *)(void *)&memory_token);
  ++freed_memories;
  return MTML_SUCCESS;
}

static MtmlReturn fake_vpu_init_status;

static MtmlReturn fake_device_init_vpu(const MtmlDevice *dev, MtmlVpu **vpu) {
  (void)dev;
  if (fake_vpu_init_status != MTML_SUCCESS)
    return fake_vpu_init_status;
  *vpu = (MtmlVpu *)(void *)&vpu_token;
  return MTML_SUCCESS;
}

static MtmlReturn fake_device_free_vpu(MtmlVpu *vpu) {
  CHECK(vpu == (MtmlVpu *)(void *)&vpu_token);
  ++freed_vpus;
  return MTML_SUCCESS;
}

static MtmlReturn fake_device_name(const MtmlDevice *dev, char *name, unsigned int length) {
  (void)dev;
  snprintf(name, length, "MTT S5000");
  return MTML_SUCCESS;
}

static MtmlReturn fake_pci_status;
static char fake_pci_sbdf[32] = "00000000:03:00.0";

static MtmlReturn fake_device_pci(const MtmlDevice *dev, MtmlPciInfo *pci) {
  (void)dev;
  if (fake_pci_status != MTML_SUCCESS)
    return fake_pci_status;
  memset(pci, 0, sizeof(*pci));
  snprintf(pci->sbdf, sizeof(pci->sbdf), "%s", fake_pci_sbdf);
  pci->segment = 0;
  pci->bus = 0x03;
  pci->device = 0;
  pci->pciMaxGen = 5;
  pci->pciCurGen = 5;
  pci->pciMaxWidth = 16;
  pci->pciCurWidth = 16;
  return MTML_SUCCESS;
}

static MtmlReturn fake_device_power(const MtmlDevice *dev, unsigned int *power) {
  (void)dev;
  *power = 825000;
  return MTML_SUCCESS;
}

static MtmlReturn fake_power_limit_status;
static unsigned power_limit_calls;

static MtmlReturn fake_device_power_limit(const MtmlDevice *dev, unsigned int *limit) {
  (void)dev;
  ++power_limit_calls;
  if (fake_power_limit_status != MTML_SUCCESS)
    return fake_power_limit_status;
  *limit = 900000;
  return MTML_SUCCESS;
}

static MtmlReturn fake_device_enforced_power_limit(const MtmlDevice *dev, unsigned int *limit) {
  (void)dev;
  *limit = 800000;
  return MTML_SUCCESS;
}

static MtmlReturn fake_pcie_start_status;
static unsigned pcie_start_calls, pcie_stop_calls, pcie_data_calls;
static unsigned long long fake_pcie_tx, fake_pcie_rx;

static MtmlReturn fake_device_start_pcie_perf(const MtmlDevice *dev, unsigned int *perf_id) {
  (void)dev;
  ++pcie_start_calls;
  if (fake_pcie_start_status != MTML_SUCCESS)
    return fake_pcie_start_status;
  *perf_id = 0x1234;
  return MTML_SUCCESS;
}

static MtmlReturn fake_device_stop_pcie_perf(const MtmlDevice *dev, unsigned int perf_id) {
  (void)dev;
  CHECK(perf_id == 0x1234);
  ++pcie_stop_calls;
  return MTML_SUCCESS;
}

static MtmlReturn fake_device_get_pcie_bandwidth(const MtmlDevice *dev, unsigned int perf_id,
                                                 MtmlPcieBandWidthData *data) {
  (void)dev;
  CHECK(perf_id == 0x1234);
  ++pcie_data_calls;
  memset(data, 0, sizeof(*data));
  data->tx = fake_pcie_tx;
  data->rx = fake_pcie_rx;
  data->window_start_ns = 1000;
  data->window_end_ns = 1000000000;
  return MTML_SUCCESS;
}

static MtmlReturn fake_mtlink_spec_status;
static unsigned int fake_mtlink_version;
static unsigned int fake_mtlink_link_num;
static unsigned int fake_mtlink_up_mask;
static unsigned int fake_mtlink_state_calls, fake_mtlink_start_calls, fake_mtlink_stop_calls;
static unsigned int fake_mtlink_data_calls, fake_mtlink_error_calls;
static unsigned long long fake_mtlink_tx, fake_mtlink_rx;
static unsigned long long fake_mtlink_window_start_ns, fake_mtlink_window_end_ns;
static unsigned long long fake_mtlink_error_values[6];

static MtmlReturn fake_device_mtlink_spec(const MtmlDevice *dev, MtmlMtLinkSpec *spec) {
  (void)dev;
  if (fake_mtlink_spec_status != MTML_SUCCESS)
    return fake_mtlink_spec_status;
  memset(spec, 0, sizeof(*spec));
  spec->version = fake_mtlink_version;
  spec->bandWidth = 56;
  spec->linkNum = fake_mtlink_link_num;
  return MTML_SUCCESS;
}

static MtmlReturn fake_device_mtlink_state(const MtmlDevice *dev, unsigned int link, MtmlMtLinkState *state) {
  (void)dev;
  ++fake_mtlink_state_calls;
  if (link >= fake_mtlink_link_num)
    return MTML_ERROR_INVALID_ARGUMENT;
  *state = (fake_mtlink_up_mask & (1u << link)) ? MTML_MTLINK_STATE_UP : MTML_MTLINK_STATE_DOWN;
  return MTML_SUCCESS;
}

static MtmlReturn fake_device_start_mtlink_perf(const MtmlDevice *dev, unsigned int link, unsigned int *perf_id) {
  (void)dev;
  ++fake_mtlink_start_calls;
  if (link >= fake_mtlink_link_num)
    return MTML_ERROR_INVALID_ARGUMENT;
  *perf_id = 0x2000u + link;
  return MTML_SUCCESS;
}

static MtmlReturn fake_device_stop_mtlink_perf(const MtmlDevice *dev, unsigned int link, unsigned int perf_id) {
  (void)dev;
  CHECK(perf_id == 0x2000u + link);
  ++fake_mtlink_stop_calls;
  return MTML_SUCCESS;
}

static MtmlReturn fake_device_get_mtlink_bandwidth(const MtmlDevice *dev, unsigned int link,
                                                   unsigned int perf_id, MtmlMtLinkBandWidthData *data) {
  (void)dev;
  CHECK(perf_id == 0x2000u + link);
  ++fake_mtlink_data_calls;
  memset(data, 0, sizeof(*data));
  data->tx = fake_mtlink_tx;
  data->rx = fake_mtlink_rx;
  data->window_start_ns = fake_mtlink_window_start_ns;
  data->window_end_ns = fake_mtlink_window_end_ns;
  return MTML_SUCCESS;
}

static MtmlReturn fake_device_mtlink_error(const MtmlDevice *dev, unsigned int link, unsigned int type,
                                           unsigned long long *value) {
  (void)dev;
  ++fake_mtlink_error_calls;
  if (link >= fake_mtlink_link_num || type >= 6)
    return MTML_ERROR_INVALID_ARGUMENT;
  *value = fake_mtlink_error_values[type] + link;
  return MTML_SUCCESS;
}

static MtmlReturn fake_device_cores(const MtmlDevice *dev, unsigned int *cores) {
  (void)dev;
  *cores = 8;
  return MTML_SUCCESS;
}

static MtmlReturn fake_device_fan_count(const MtmlDevice *dev, unsigned int *count) {
  (void)dev;
  *count = 2;
  return MTML_SUCCESS;
}

static MtmlReturn fake_device_fan_speed(const MtmlDevice *dev, unsigned int index, unsigned int *speed) {
  (void)dev;
  CHECK(index == 0);
  *speed = 55;
  return MTML_SUCCESS;
}

static MtmlReturn fake_device_fan_rpm(const MtmlDevice *dev, unsigned int index, unsigned int *rpm) {
  (void)dev;
  CHECK(index == 0);
  *rpm = 2200;
  return MTML_SUCCESS;
}

static MtmlReturn fake_gpu_util(const MtmlGpu *gpu, unsigned int *util) {
  CHECK(gpu == (MtmlGpu *)(void *)&gpu_token);
  *util = 93;
  return MTML_SUCCESS;
}

static MtmlReturn fake_gpu_temp(const MtmlGpu *gpu, int *temp) {
  (void)gpu;
  *temp = 48;
  return MTML_SUCCESS;
}

static MtmlReturn fake_gpu_clock(const MtmlGpu *gpu, unsigned int *clock) {
  (void)gpu;
  *clock = 1835;
  return MTML_SUCCESS;
}

static MtmlReturn fake_gpu_max_clock(const MtmlGpu *gpu, unsigned int *clock) {
  (void)gpu;
  (void)clock;
  return MTML_ERROR_NOT_SUPPORTED;
}

static MtmlReturn fake_gpu_temp_threshold(const MtmlGpu *gpu, int type, int *temp) {
  (void)gpu;
  if (type == MTML_TEMPERATURE_THRESHOLD_SHUTDOWN)
    *temp = 110;
  else if (type == MTML_TEMPERATURE_THRESHOLD_SLOWDOWN)
    *temp = 95;
  else
    return MTML_ERROR_INVALID_ARGUMENT;
  return MTML_SUCCESS;
}

static MtmlReturn fake_memory_total(const MtmlMemory *mem, unsigned long long *total) {
  CHECK(mem == (MtmlMemory *)(void *)&memory_token);
  *total = 85899345920ULL;
  return MTML_SUCCESS;
}

static MtmlReturn fake_memory_used(const MtmlMemory *mem, unsigned long long *used) {
  CHECK(mem == (MtmlMemory *)(void *)&memory_token);
  *used = 71365984256ULL;
  return MTML_SUCCESS;
}

static MtmlReturn fake_memory_util(const MtmlMemory *mem, unsigned int *util) {
  (void)mem;
  *util = 83;
  return MTML_SUCCESS;
}

static MtmlReturn fake_memory_clock(const MtmlMemory *mem, unsigned int *clock) {
  (void)mem;
  *clock = 2500;
  return MTML_SUCCESS;
}

static MtmlReturn fake_memory_max_clock(const MtmlMemory *mem, unsigned int *clock) {
  (void)mem;
  (void)clock;
  return MTML_ERROR_NOT_SUPPORTED;
}

static MtmlReturn fake_memory_temp(const MtmlMemory *mem, int *temp) {
  (void)mem;
  *temp = 50;
  return MTML_SUCCESS;
}

static MtmlReturn fake_memory_type(const MtmlMemory *mem, MtmlMemoryType *type) {
  (void)mem;
  *type = MTML_MEM_TYPE_GDDR6;
  return MTML_SUCCESS;
}

static MtmlReturn fake_vpu_util(const MtmlVpu *vpu, MtmlCodecUtil *util) {
  CHECK(vpu == (MtmlVpu *)(void *)&vpu_token);
  memset(util, 0, sizeof(*util));
  util->util = 30;
  util->encUtil = 10;
  util->decUtil = 20;
  return MTML_SUCCESS;
}

static MtmlReturn fake_process_count_status;
static unsigned int fake_process_count;
static MtmlReturn fake_process_get_status;

static MtmlReturn fake_process_count_query(const MtmlDevice *dev, unsigned int *count) {
  (void)dev;
  if (fake_process_count_status != MTML_SUCCESS)
    return fake_process_count_status;
  *count = fake_process_count;
  return MTML_SUCCESS;
}

static MtmlReturn fake_process_get_query(const MtmlDevice *dev, unsigned int count,
                                         MtmlProcessMemoryUsage *usages) {
  (void)dev;
  if (fake_process_get_status != MTML_SUCCESS)
    return fake_process_get_status;
  CHECK(count == fake_process_count);
  if (fake_process_count < 1)
    return MTML_SUCCESS;
  memset(usages, 0, count * sizeof(*usages));
  usages[0].pid = 100;
  usages[0].usedGpuMemory = 4096;
  if (count > 1) {
    usages[1].pid = 0;
    usages[1].usedGpuMemory = 999;
  }
  return MTML_SUCCESS;
}

static void install_fakes(void) {
  memset(&library_token, 0, sizeof(library_token));
  mtt_error = NULL;
  mtt_devices = NULL;
  mtt_device_count = 0;
  mtml_initialized = true;
  mtml_library = (MtmlLibrary *)(void *)&library_token;
  mtml_lib_handle = NULL;
  freed_devices = freed_gpus = freed_memories = freed_vpus = library_shutdowns = 0;
  fake_vpu_init_status = MTML_SUCCESS;
  fake_pci_status = MTML_SUCCESS;
  snprintf(fake_pci_sbdf, sizeof(fake_pci_sbdf), "00000000:03:00.0");
  fake_power_limit_status = MTML_SUCCESS;
  power_limit_calls = 0;
  fake_pcie_start_status = MTML_SUCCESS;
  pcie_start_calls = pcie_stop_calls = pcie_data_calls = 0;
  fake_pcie_tx = 54321;
  fake_pcie_rx = 12345;
  fake_mtlink_spec_status = MTML_SUCCESS;
  fake_mtlink_version = 20000;
  fake_mtlink_link_num = 2;
  fake_mtlink_up_mask = 0x3;
  fake_mtlink_state_calls = fake_mtlink_start_calls = fake_mtlink_stop_calls = 0;
  fake_mtlink_data_calls = fake_mtlink_error_calls = 0;
  fake_mtlink_tx = 1048576;
  fake_mtlink_rx = 2097152;
  fake_mtlink_window_start_ns = 1000000000ULL;
  fake_mtlink_window_end_ns = 2000000000ULL;
  memset(fake_mtlink_error_values, 0, sizeof(fake_mtlink_error_values));
  fake_mtlink_error_values[0] = 100;
  fake_mtlink_error_values[1] = 200;
  fake_mtlink_error_values[5] = 1000;
  fake_process_count_status = MTML_SUCCESS;
  fake_process_count = 2;
  fake_process_get_status = MTML_SUCCESS;

  mtmlLibraryInit = NULL;
  mtmlLibraryShutDown = fake_library_shutdown;
  mtmlLibraryCountDevice = fake_library_count_device;
  mtmlLibraryInitDeviceByIndex = fake_library_init_device;
  mtmlLibraryFreeDevice = fake_library_free_device;
  mtmlErrorString = NULL;
  mtmlDeviceGetName = fake_device_name;
  mtmlDeviceGetPciInfo = fake_device_pci;
  mtmlDeviceGetPowerUsage = fake_device_power;
  mtmlDeviceGetPowerLimit = fake_device_power_limit;
  mtmlDeviceGetEnforcedPowerLimit = fake_device_enforced_power_limit;
  mtmlDeviceStartPciePerf = fake_device_start_pcie_perf;
  mtmlDeviceStopPciePerf = fake_device_stop_pcie_perf;
  mtmlDeviceGetPcieBandWidthData = fake_device_get_pcie_bandwidth;
  mtmlDeviceGetMtLinkSpec = fake_device_mtlink_spec;
  mtmlDeviceGetMtLinkState = fake_device_mtlink_state;
  mtmlDeviceStartMtLinkPerf = fake_device_start_mtlink_perf;
  mtmlDeviceStopMtLinkPerf = fake_device_stop_mtlink_perf;
  mtmlDeviceGetMtLinkBandWidthData = fake_device_get_mtlink_bandwidth;
  mtmlDeviceGetMtLinkErrorCounter = fake_device_mtlink_error;
  mtmlDeviceCountGpuCores = fake_device_cores;
  mtmlDeviceCountFan = fake_device_fan_count;
  mtmlDeviceGetFanSpeed = fake_device_fan_speed;
  mtmlDeviceGetFanRpm = fake_device_fan_rpm;
  mtmlDeviceCountProcessMemoryUsages = fake_process_count_query;
  mtmlDeviceGetProcessMemoryUsages = fake_process_get_query;
  mtmlDeviceInitGpu = fake_device_init_gpu;
  mtmlDeviceFreeGpu = fake_device_free_gpu;
  mtmlGpuGetUtilization = fake_gpu_util;
  mtmlGpuGetTemperature = fake_gpu_temp;
  mtmlGpuGetClock = fake_gpu_clock;
  mtmlGpuGetMaxClock = fake_gpu_max_clock;
  mtmlGpuGetTemperatureThreshold = fake_gpu_temp_threshold;
  mtmlDeviceInitMemory = fake_device_init_memory;
  mtmlDeviceFreeMemory = fake_device_free_memory;
  mtmlMemoryGetTotal = fake_memory_total;
  mtmlMemoryGetUsed = fake_memory_used;
  mtmlMemoryGetUtilization = fake_memory_util;
  mtmlMemoryGetClock = fake_memory_clock;
  mtmlMemoryGetMaxClock = fake_memory_max_clock;
  mtmlMemoryGetTemperature = fake_memory_temp;
  mtmlMemoryGetType = fake_memory_type;
  mtmlDeviceInitVpu = fake_device_init_vpu;
  mtmlDeviceFreeVpu = fake_device_free_vpu;
  mtmlVpuGetUtilization = fake_vpu_util;
}

static int test_pci_format(const char *sbdf, MtmlReturn status, const char *expected) {
  LIST_HEAD(devices);
  unsigned int count = 0;
  install_fakes();
  snprintf(fake_pci_sbdf, sizeof(fake_pci_sbdf), "%s", sbdf);
  fake_pci_status = status;
  CHECK(mtt_get_devices(&devices, &count));
  CHECK(count == 1);
  CHECK(strcmp(mtt_devices[0].base.pdev, expected) == 0);
  list_del(&mtt_devices[0].base.list);
  mtt_shutdown();
  CHECK(freed_devices == 1);
  CHECK(freed_gpus == 1);
  CHECK(freed_memories == 1);
  CHECK(freed_vpus == 1);
  CHECK(library_shutdowns == 1);
  return 0;
}

static int test_devices_and_static_info(void) {
  LIST_HEAD(devices);
  unsigned int count = 0;
  install_fakes();
  CHECK(mtt_get_devices(&devices, &count));
  CHECK(count == 1);
  struct gpu_info *base = &mtt_devices[0].base;
  CHECK(base->vendor == &gpu_vendor_mtt);
  CHECK(strcmp(base->pdev, "0000:03:00.0") == 0);
  mtt_static_info(base);
  struct gpuinfo_static_info *info = &base->static_info;
  CHECK(strcmp(info->device_name, "MTT S5000") == 0);
  CHECK(GPUINFO_STATIC_FIELD_VALID(info, device_name));
  CHECK(strcmp(info->memory_type, "GDDR6") == 0);
  CHECK(info->max_pcie_gen == 5);
  CHECK(info->max_pcie_link_width == 16);
  CHECK(info->n_shared_cores == 8);
  CHECK(info->temperature_shutdown_threshold == 110);
  CHECK(info->temperature_slowdown_threshold == 95);
  CHECK(info->mem_temp_sensor);
  CHECK(mtt_devices[0].fan_count == 2);
  CHECK(GPUINFO_STATIC_FIELD_VALID(info, nvlink_link_count));
  CHECK(info->nvlink_link_count == 2);
  CHECK(GPUINFO_STATIC_FIELD_VALID(info, nvlink_version));
  CHECK(info->nvlink_version == 2);
  CHECK(fake_mtlink_state_calls == 2);
  CHECK(fake_mtlink_start_calls == 2);
  list_del(&base->list);
  mtt_shutdown();
  return 0;
}

static int test_dynamic_info(void) {
  LIST_HEAD(devices);
  unsigned int count = 0;
  install_fakes();
  CHECK(mtt_get_devices(&devices, &count));
  CHECK(count == 1);
  struct gpu_info *base = &mtt_devices[0].base;
  mtt_static_info(base);
  mtt_dynamic_info(base);
  const struct gpuinfo_dynamic_info *info = &base->dynamic_info;
  CHECK(info->gpu_util_rate == 93);
  CHECK(info->gpu_clock_speed == 1835);
  CHECK(!GPUINFO_DYNAMIC_FIELD_VALID(info, gpu_clock_speed_max));
  CHECK(info->mem_clock_speed == 2500);
  CHECK(info->total_memory == 85899345920ULL);
  CHECK(info->used_memory == 71365984256ULL);
  CHECK(info->free_memory == 85899345920ULL - 71365984256ULL);
  CHECK(info->mem_util_rate == 83);
  CHECK(info->gpu_temp == 48);
  CHECK(info->mem_temp == 50);
  CHECK(info->power_draw == 825000);
  CHECK(info->power_draw_max == 900000);
  CHECK(info->encoder_rate == 10);
  CHECK(info->decoder_rate == 20);
  CHECK(info->fan_speed == 55);
  CHECK(info->fan_rpm == 2200);
  CHECK(info->pcie_link_gen == 5);
  CHECK(info->pcie_link_width == 16);
  CHECK(pcie_start_calls == 1);
  CHECK(mtt_devices[0].pcie_perf_started);
  CHECK(pcie_data_calls == 1);
  CHECK(GPUINFO_DYNAMIC_FIELD_VALID(info, pcie_rx));
  CHECK(GPUINFO_DYNAMIC_FIELD_VALID(info, pcie_tx));
  CHECK(info->pcie_rx == 12345);
  CHECK(info->pcie_tx == 54321);
  CHECK(fake_mtlink_data_calls == 2);
  CHECK(GPUINFO_DYNAMIC_FIELD_VALID(info, nvlink_rx));
  CHECK(GPUINFO_DYNAMIC_FIELD_VALID(info, nvlink_tx));
  CHECK(info->nvlink_tx == 2048ULL);
  CHECK(info->nvlink_rx == 4096ULL);
  CHECK(GPUINFO_DYNAMIC_FIELD_VALID(info, nvlink_flit_errors));
  CHECK(GPUINFO_DYNAMIC_FIELD_VALID(info, nvlink_crc_errors));
  CHECK(GPUINFO_DYNAMIC_FIELD_VALID(info, nvlink_ecc_errors));
  CHECK(info->nvlink_flit_errors == 0);
  CHECK(info->nvlink_crc_errors == 0);
  CHECK(info->nvlink_ecc_errors == 0);

  /* MtLink counters are cumulative: only errors since nvtop started are shown. */
  fake_mtlink_error_values[0] += 5;
  fake_mtlink_error_values[1] += 7;
  fake_mtlink_error_values[5] += 11;
  mtt_dynamic_info(base);
  CHECK(info->nvlink_flit_errors == 10);
  CHECK(info->nvlink_crc_errors == 14);
  CHECK(info->nvlink_ecc_errors == 22);
  fake_mtlink_error_values[0] = 100;
  fake_mtlink_error_values[1] = 200;
  fake_mtlink_error_values[5] = 1000;

  /* Very large rates are saturated instead of overflowing the nvtop field. */
  fake_pcie_tx = UINT_MAX + 5ULL;
  fake_pcie_rx = UINT_MAX + 7ULL;
  mtt_dynamic_info(base);
  CHECK(base->dynamic_info.pcie_rx == UINT_MAX);
  CHECK(base->dynamic_info.pcie_tx == UINT_MAX);
  fake_pcie_tx = 54321;
  fake_pcie_rx = 12345;

  /* Fall back to the enforced power limit when the configured one is unsupported. */
  fake_power_limit_status = MTML_ERROR_NOT_SUPPORTED;
  mtt_dynamic_info(base);
  CHECK(base->dynamic_info.power_draw_max == 800000);

  list_del(&base->list);
  mtt_shutdown();
  return 0;
}

static int test_processes(void) {
  LIST_HEAD(devices);
  unsigned int count = 0;
  install_fakes();
  CHECK(mtt_get_devices(&devices, &count));
  CHECK(count == 1);
  struct gpu_info *base = &mtt_devices[0].base;
  mtt_processes(base);
  CHECK(base->processes_query_succeeded);
  CHECK(base->processes_count == 1);
  CHECK(base->processes[0].pid == 100);
  CHECK(base->processes[0].type == gpu_process_compute);
  CHECK(GPUINFO_PROCESS_FIELD_VALID(&base->processes[0], gpu_memory_usage));
  CHECK(base->processes[0].gpu_memory_usage == 4096);

  fake_process_count = 0;
  mtt_processes(base);
  CHECK(base->processes_query_succeeded);
  CHECK(base->processes_count == 0);

  fake_process_count = 2;
  fake_process_get_status = MTML_ERROR_DRIVER_FAILURE;
  mtt_processes(base);
  CHECK(!base->processes_query_succeeded);
  CHECK(base->processes_count == 0);

  fake_process_get_status = MTML_SUCCESS;
  fake_process_count_status = MTML_ERROR_NOT_SUPPORTED;
  mtt_processes(base);
  CHECK(!base->processes_query_succeeded);

  free(base->processes);
  base->processes = NULL;
  list_del(&base->list);
  mtt_shutdown();
  return 0;
}

static int test_pcie_perf_unavailable(void) {
  LIST_HEAD(devices);
  unsigned int count = 0;
  install_fakes();
  fake_pcie_start_status = MTML_ERROR_NOT_SUPPORTED;
  CHECK(mtt_get_devices(&devices, &count));
  CHECK(count == 1);
  CHECK(!mtt_devices[0].pcie_perf_started);
  struct gpu_info *base = &mtt_devices[0].base;
  mtt_static_info(base);
  mtt_dynamic_info(base);
  const struct gpuinfo_dynamic_info *info = &base->dynamic_info;
  CHECK(!GPUINFO_DYNAMIC_FIELD_VALID(info, pcie_rx));
  CHECK(!GPUINFO_DYNAMIC_FIELD_VALID(info, pcie_tx));
  CHECK(pcie_data_calls == 0);
  list_del(&base->list);
  mtt_shutdown();
  CHECK(pcie_stop_calls == 0);
  return 0;
}

static int test_mtlink_unavailable(void) {
  LIST_HEAD(devices);
  unsigned int count = 0;
  install_fakes();
  fake_mtlink_spec_status = MTML_ERROR_NOT_SUPPORTED;
  CHECK(mtt_get_devices(&devices, &count));
  CHECK(count == 1);
  CHECK(!mtt_devices[0].mtlink_supported);
  CHECK(mtt_devices[0].mtlink_perf_ids == NULL);
  CHECK(fake_mtlink_start_calls == 0);
  struct gpu_info *base = &mtt_devices[0].base;
  mtt_static_info(base);
  mtt_dynamic_info(base);
  CHECK(!GPUINFO_STATIC_FIELD_VALID(&base->static_info, nvlink_link_count));
  CHECK(!GPUINFO_DYNAMIC_FIELD_VALID(&base->dynamic_info, nvlink_rx));
  CHECK(!GPUINFO_DYNAMIC_FIELD_VALID(&base->dynamic_info, nvlink_tx));
  CHECK(!GPUINFO_DYNAMIC_FIELD_VALID(&base->dynamic_info, nvlink_flit_errors));
  list_del(&base->list);
  mtt_shutdown();
  CHECK(fake_mtlink_stop_calls == 0);
  return 0;
}

static int test_mtlink_active_links(void) {
  LIST_HEAD(devices);
  unsigned int count = 0;
  install_fakes();
  fake_mtlink_up_mask = 0x1;
  CHECK(mtt_get_devices(&devices, &count));
  CHECK(count == 1);
  CHECK(mtt_devices[0].mtlink_supported);
  CHECK(mtt_devices[0].mtlink_active_links == 1);
  CHECK(fake_mtlink_start_calls == 1);
  struct gpu_info *base = &mtt_devices[0].base;
  mtt_static_info(base);
  mtt_dynamic_info(base);
  CHECK(base->static_info.nvlink_link_count == 1);
  CHECK(base->dynamic_info.nvlink_tx == 1024ULL);
  CHECK(base->dynamic_info.nvlink_rx == 2048ULL);
  CHECK(base->dynamic_info.nvlink_flit_errors == 0);
  CHECK(base->dynamic_info.nvlink_crc_errors == 0);
  CHECK(base->dynamic_info.nvlink_ecc_errors == 0);
  list_del(&base->list);
  mtt_shutdown();
  CHECK(fake_mtlink_stop_calls == 1);
  return 0;
}

static int test_double_enumeration_and_shutdown(void) {
  LIST_HEAD(first);
  LIST_HEAD(second);
  unsigned int count = 0;
  install_fakes();
  CHECK(mtt_get_devices(&first, &count));
  CHECK(count == 1);
  CHECK(!mtt_get_devices(&second, &count));
  CHECK(count == 0);
  CHECK(strstr(mtt_last_error(), "already enumerated") != NULL);
  list_del(&mtt_devices[0].base.list);
  mtt_shutdown();
  CHECK(mtmlLibraryCountDevice == NULL);
  CHECK(mtmlDeviceGetName == NULL);
  CHECK(mtmlDeviceInitGpu == NULL);
  CHECK(mtmlGpuGetUtilization == NULL);
  CHECK(mtmlDeviceGetProcessMemoryUsages == NULL);
  CHECK(mtmlDeviceStartPciePerf == NULL);
  CHECK(mtmlDeviceStopPciePerf == NULL);
  CHECK(mtmlDeviceGetPcieBandWidthData == NULL);
  CHECK(mtmlDeviceGetMtLinkSpec == NULL);
  CHECK(mtmlDeviceGetMtLinkState == NULL);
  CHECK(mtmlDeviceStartMtLinkPerf == NULL);
  CHECK(mtmlDeviceStopMtLinkPerf == NULL);
  CHECK(mtmlDeviceGetMtLinkBandWidthData == NULL);
  CHECK(mtmlDeviceGetMtLinkErrorCounter == NULL);
  CHECK(pcie_stop_calls == 1);
  CHECK(fake_mtlink_stop_calls == 2);
  mtml_initialized = false;
  return 0;
}

int main(void) {
  if (test_pci_format("00000000:03:00.0", MTML_SUCCESS, "0000:03:00.0"))
    return 1;
  if (test_pci_format("00000000:A8:00.1", MTML_SUCCESS, "0000:a8:00.1"))
    return 1;
  if (test_pci_format("", MTML_ERROR_NOT_SUPPORTED, "mtt-0"))
    return 1;
  if (test_devices_and_static_info())
    return 1;
  if (test_dynamic_info())
    return 1;
  if (test_pcie_perf_unavailable())
    return 1;
  if (test_mtlink_unavailable())
    return 1;
  if (test_mtlink_active_links())
    return 1;
  if (test_processes())
    return 1;
  if (test_double_enumeration_and_shutdown())
    return 1;
  return 0;
}

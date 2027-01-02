// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define XNU_TARGET_OS_OSX 1
static struct boot_log_header *boot_log_live;
static uint64_t boot_log_first_lba = 0x100000;
static char boot_log_tag[] = "private-tag";
static uint32_t log_diag_on, log_diag_export_at;
static volatile int32_t native_adsp_stats[16] = {10, -22};
static volatile int32_t native_qrtr_stats[16] = {3};
static unsigned battery, audio, samples;
static int PE_parse_boot_argn(const char *key, unsigned *value, size_t bytes) {
  assert(bytes == sizeof *value);
  if (!strcmp(key, "battery")) *value = battery;
  else if (!strcmp(key, "log-audio")) *value = audio;
  else return 0;
  return 1;
}
static const char *sample;
int nx_battery_text(char *out, size_t size) {
  ++samples;
  return snprintf(out, size, "%s", sample);
}
static volatile uint32_t native_hid_input_events[8] = {[5] = 17};
static volatile uint32_t native_legacy_swapstat[16] = {[0] = 94, [6] = 80, [11] = 93};
volatile uint32_t nx_touch_stats[8] = {[5] = 9, [6] = 4}, native_legacy_panel_off;
volatile uint64_t native_gop_gpu_offers = 78, native_gop_gpu_completions = 77;
volatile uint64_t native_gop_gpu_failures, nx_rotation_cpu_frames = 0x10000000aULL;
int32_t native_gpu_zap[8];
volatile uint32_t native_gpu_fault_irq[8], native_adreno_recovery[8];
uint32_t native_gpu_restart[4];
static unsigned worker, reads;
unsigned nx_host_worker_state(void) {++reads; return worker;}
#include "BatteryLog.inc"

enum {Blocks = 8192};
static uint8_t *medium;
static int read_blocks(uint64_t at, uint32_t n, void *dst) {
  assert(at + n <= Blocks);
  memcpy(dst, medium + at * LogBlock, n * LogBlock);
  return 1;
}
static void release_blocks(void *buf, size_t bytes) {
  (void)bytes;
  free(buf);
}
static void snapshot(void) {
  uint32_t bytes = 0;
  uint8_t *blob = prev_log_copy(boot_log_first_lba, Blocks, read_blocks, malloc, release_blocks, &bytes);
  assert(blob);
  free(boot_log_prev);
  boot_log_prev = blob;
  boot_log_prev_bytes = bytes;
}
static const char full[] = "phase=6 percent=83 usb=1 details=1 status=2 uv=7829200 ua=-300500 decic=293";
static const char empty[] = "phase=9 percent=-1 usb=-1 details=0";
static char out[16384];

static void gpu_status(void) {
  char row[256];
  native_gpu_zap[0] = 6;
  native_gpu_zap[5] = -13;
  native_gpu_fault_irq[0] = 5;
  native_gpu_fault_irq[1] = native_gpu_fault_irq[2] = 0x800000;
  native_adreno_recovery[0] = 4;
  native_adreno_recovery[1] = 3;
  native_adreno_recovery[2] = 1;
  native_gpu_restart[0] = 3;
  native_gpu_restart[1] = 7;
  const char expected[] = "[gpu zap] stage=6 init=0 setup=0 auth=-13 secure=0 irq=5 last=800000 seen=800000 hangs=4 restarts=3 failed=1 board=3 step=7";
  assert(nx_gpu_state_text(row, sizeof row) == (int)sizeof expected-1 && !strcmp(row, expected));
  assert(!nx_gpu_state_text(NULL, sizeof row) && !nx_gpu_state_text(row, 0));
  assert(!nx_gpu_state_text(row, sizeof expected-1) && !*row);
  assert(nx_gpu_state_text(row, sizeof expected) == (int)sizeof expected-1 && !strcmp(row, expected));
  native_gpu_zap[0] = 9;
  native_gpu_zap[5] = 0;
  native_gpu_restart[1] = 0;
  assert(nx_gpu_state_text(row, sizeof row) > 0 && strstr(row, "stage=9 init=0 setup=0 auth=0 secure=0"));
  for (unsigned i=0; i<8; ++i) {
    native_gpu_zap[i] = INT32_MIN;
    native_gpu_fault_irq[i] = native_adreno_recovery[i] = UINT32_MAX;
  }
  native_gpu_restart[0] = native_gpu_restart[1] = UINT32_MAX;
  assert(nx_gpu_state_text(row, sizeof row) > 0 && strstr(row, "step=4294967295"));
}

static void record(uint32_t seq) {
  struct boot_log_header *h = boot_log_live;
  char *slot = (char *)medium + (LogSlotFirst + seq % h->slot_count * LogSlotBlocks) * LogBlock;
  size_t n = compose(slot, LogBlock, seq, seq * 2);
  n = put(slot, n, LogBlock, "[adsp] private-dsp-note", 64);
  n = log_groups_filter(slot, n);
  slot[n] = 0;
  strcpy(slot + LogBlock, "[adsp nxbat] private stale tail");
  h->slots_written = seq + 1;
  h->uptime_s = seq * 2;
}

int main(void) {
  gpu_status();
  medium = calloc(Blocks, LogBlock);
  assert(medium);
  boot_log_live = (struct boot_log_header *)medium;
  *boot_log_live = (struct boot_log_header){
    .magic = "SHLOG001", .version = 5, .header_bytes = sizeof *boot_log_live,
    .boot_id = 0xabcdef, .first_lba = boot_log_first_lba, .window_blocks = Blocks,
    .msg_first = LogMsgFirst, .msg_blocks = LogMsgBlocks, .slot_first = LogSlotFirst,
    .slot_blocks = LogSlotBlocks, .slot_count = (Blocks - LogSlotFirst) / LogSlotBlocks
  };
  strcpy((char *)medium + LogBlock, "private kernel messages");
  assert(!nx_battery_prev_text(out, sizeof out) && !*out);
  for (battery = 0; battery <= 3; ++battery) {
    for (audio = 0; audio <= 2; ++audio) {
      if (battery == 2 && audio == 1) continue;
      log_groups_read();
      record(0);
      snapshot();
      assert(!samples && !reads && !nx_battery_prev_text(out, sizeof out));
      assert(!nx_desk_prev_text(out, sizeof out));
    }
  }
  battery = 2;
  audio = 1;
  log_groups_read();
  sample = empty;
  record(0);
  sample = full;
  worker = 2;
  native_legacy_panel_off = 1;
  record(1);
  snapshot();
  const char expected[] =
    "[adsp nxbat] boot=0000000000abcdef seq=0 t=0 st=10 err=-22 qrtr=3 phase=9 percent=-1 usb=-1 details=0\n"
    "[adsp nxbat] boot=0000000000abcdef seq=1 t=2 st=10 err=-22 qrtr=3 phase=6 percent=83 usb=1 details=1 status=2 uv=7829200 ua=-300500 decic=293";
  assert(nx_battery_prev_text(out, sizeof expected) == (int)sizeof expected - 1 && !strcmp(out, expected));
  assert(nx_battery_prev_text(out, sizeof expected - 1) == -1 && !*out);
  assert(nx_battery_prev_text(NULL, 0) == -1);
  const char desktop[] =
    "seq=0 t=0 off=0 swap=94/93 waits=80 gpu=78/77 cpu=10 fail=0 touch=9/4 keys=17 host=0\n"
    "seq=1 t=2 off=1 swap=94/93 waits=80 gpu=78/77 cpu=10 fail=0 touch=9/4 keys=17 host=2";
  assert(reads == 2);
  assert(nx_desk_prev_text(out, sizeof desktop) == (int)sizeof desktop - 1 && !strcmp(out, desktop));
  assert(nx_desk_prev_text(out, sizeof desktop - 1) == -1 && !*out);
  assert(nx_desk_prev_text(NULL, 0) == -1);

  // Old slot identity, invalid numeric data and text after the slot or row
  // must not be returned. A valid independent slot still survives.
  char *slot = (char *)boot_log_prev + PrevPrefix + LogSlotFirst * LogBlock;
  char *row = strstr(slot, "[adsp nxbat]");
  assert(row);
  char *desk = strstr(slot, "[nx desk]");
  assert(desk);
  const char *valid_desk = strchr(desktop, '\n') + 1;
  const char *broken[] = {"boot=0", "seq=0", " t=0", "off=0", "host=0", "host=0\n"};
  for (unsigned i = 0; i < sizeof broken / sizeof broken[0]; ++i) {
    char *p = strstr(desk, broken[i]);
    assert(p);
    p += strlen(broken[i]) - 1;
    char saved = *p;
    *p = '9';
    assert(nx_desk_prev_text(out, sizeof out) > 0 && !strcmp(out, valid_desk));
    assert(nx_battery_prev_text(out, sizeof out) > 0 && !strcmp(out, expected));
    *p = saved;
  }
  char *swap = strstr(desk, "swap=94/");
  assert(swap);
  swap[5] = '0';
  assert(nx_desk_prev_text(out, sizeof out) > 0 && !strcmp(out, valid_desk));
  swap[5] = '9';
  const char *valid = strchr(expected, '\n') + 1;
  const char *bad[] = {"#slot 0", "boot=0", "seq=0", " t=0 ", "percent=-1", "details=0\n"};
  for (unsigned i = 0; i < sizeof bad / sizeof bad[0]; ++i) {
    char *p = strstr(slot, bad[i]);
    assert(p);
    p += strlen(bad[i]) - 1;
    char saved = *p;
    *p = '9';
    assert(nx_desk_prev_text(out, sizeof out) > 0 && !strcmp(out, valid_desk));
    assert(nx_battery_prev_text(out, sizeof out) > 0 && !strcmp(out, valid));
    *p = saved;
  }
  *row = 0;
  assert(nx_battery_prev_text(out, sizeof out) > 0 && !strcmp(out, valid));
  --boot_log_prev_bytes;
  assert(!nx_battery_prev_text(out, sizeof out));
  ++boot_log_prev_bytes;
  ((struct prev_log_prefix *)boot_log_prev)->extent[2][0]++;
  assert(!nx_battery_prev_text(out, sizeof out) && !*out);

  const char *invalid[] = {
    "phase=6 percent=101 usb=1 details=0", "phase=0 percent=-0 usb=0 details=0",
    "phase=9 percent=-1 usb=-1 details=0 secret", "phase=1234567890123 percent=50 usb=1 details=0",
    "phase=6 percent=23 usb=0 details=1 status=1 uv=10 ua=-2147483648 decic=2"
  };
  for (unsigned i = 0; i < sizeof invalid / sizeof invalid[0]; ++i) {
    sample = invalid[i];
    record(0);
    snapshot();
    assert(!nx_battery_prev_text(out, sizeof out) && !nx_desk_prev_text(out, sizeof out));
  }
  sample = full;
  log_diag_on = 1;
  for (unsigned i = 0; i < 550; ++i) record(i);
  snapshot();
  memset(medium, 0, Blocks * LogBlock); // current boot overwrites the UFS window
  const unsigned frozen = samples;
  int n = nx_battery_prev_text(out, sizeof out);
  assert(n > 0 && !strstr(out, "private") && n == (int)strlen(out) && out[n - 1] != '\n');
  const char *next = out;
  for (unsigned i = 550 - PrevSlots; i < 550; ++i) {
    char key[64];
    snprintf(key, sizeof key, " seq=%u t=%u ", i, 2 * i);
    const char *end = strchr(next, '\n');
    const char *seq = strstr(next, key);
    assert(seq && (!end || seq < end));
    assert(!!end == (i < 549));
    if (end) next = end + 1;
  }
  const unsigned read_count = reads;
  n = nx_desk_prev_text(out, sizeof out);
  assert(n > 0 && !strstr(out, "private") && !strstr(out, "boot=") && !strstr(out, "nxbat"));
  assert(!strncmp(out, "seq=486 t=972 ", 14) && strstr(out, "\nseq=549 t=1098 ") && out[n-1] != '\n');
  assert(samples == frozen && reads == read_count);
  free(boot_log_prev);
  free(medium);
  return 0;
}

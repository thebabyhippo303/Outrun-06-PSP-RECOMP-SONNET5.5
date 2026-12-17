#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <iconv.h>
#include "host.h"
#include "audio.h"

static int parse_nickname(HostMachine* m, const char* text) {
  iconv_t converter = iconv_open("UTF-16LE", "UTF-8");
  if (converter == (iconv_t)-1) return 0;
  size_t left = strlen(text), remaining = sizeof(m->nickname) - 2;
  char* in = (char*)text;
  char* out = (char*)m->nickname;
  size_t rc = iconv(converter, &in, &left, &out, &remaining);
  iconv_close(converter);
  if (rc == (size_t)-1 || left || !m->nickname[0]) return 0;
  for (int i = 0; i < 8 && m->nickname[i]; ++i)
    if (m->nickname[i] < 32 || m->nickname[i] == 127) return 0;
  return 1;
}

int main(int argc, char** argv) {
  static HostMachine M;
  HostMachine* m = &M;
  const char* elf_path = NULL;
  const char* iso_path = NULL;
  const char* memstick = "memstick";
  const char* log_path = "host.log";
  const char* record_path = NULL;
  const char* nickname = "Nimbus";
  if (argc == 2 && !strcmp(argv[1],"--help")) {
    puts("Wonder Adventure for Linux\n"
         "  scripts/run.sh DISC [--nickname NAME] [--scale 1|2|3|4|6|8] [--window WxH]\n"
         "    [--fullscreen] [--no-hud] [--volume 0..100] [--no-audio] [--no-gamepad]\n"
         "    [--background-play] [--memstick ROOT] [--log FILE]\n"
         "  Replay options\n"
         "    --route 'START-END:BUTTONS;...'  --input FILE  --pad FIELD:BUTTONS[:LEN]\n"
         "    --record-input NEWFILE  --fast-until FIELD  --frames LIMIT\n"
         "  Diagnostics\n"
         "    --headless [--pace]  --stats-from FIELD  --shots A,B --shot-dir DIR\n"
         "    --scale-at FIELD:SCALE  --force-refresh  --trace  --verbose  --timeout SECONDS");
    return 0;
  }
  machine_init(m);

  for (int i = 1; i < argc; i++) {
    if (!strcmp(argv[i], "--elf") && i + 1 < argc) elf_path = argv[++i];
    else if (!strcmp(argv[i], "--iso") && i + 1 < argc) iso_path = argv[++i];
    else if (!strcmp(argv[i], "--memstick") && i + 1 < argc) memstick = argv[++i];
    else if (!strcmp(argv[i], "--log") && i + 1 < argc) log_path = argv[++i];
    else if (!strcmp(argv[i], "--headless")) m->headless = 1;
    else if (!strcmp(argv[i], "--fast-until") && i+1 < argc) m->fast_until = strtoull(argv[++i], NULL, 10);
    else if (!strcmp(argv[i], "--stats-from") && i+1 < argc) m->stats_from = strtoull(argv[++i], NULL, 10);
    else if (!strcmp(argv[i], "--pace")) m->pace_headless = 1;
    else if (!strcmp(argv[i], "--force-refresh")) m->force_refresh = 1;
    else if (!strcmp(argv[i], "--scale-at") && i+1 < argc) {
      unsigned long long field;
      int scale;
      char tail;
      if (m->scale_count >= 32 || sscanf(argv[++i], "%llu:%d%c", &field, &scale, &tail) != 2 ||
          !field || scale < 1 || scale > 8 || scale == 5 || scale == 7) {
        fprintf(stderr, "Use --scale-at FIELD:SCALE with 1,2,3,4,6,8\n");
        return 2;
      }
      m->scales[m->scale_count++] = (struct ScaleEvent){field, scale};
    }
    else if (!strcmp(argv[i], "--no-gamepad")) m->disable_gamepad = 1;
    else if (!strcmp(argv[i], "--volume") && i+1 < argc) {
      char* end;
      const char* value = argv[++i];
      long volume = strtol(value, &end, 10);
      if (end == value || *end || volume < 0 || volume > 100) {
        fprintf(stderr, "Volume must be between 0 and 100.\n");
        return 2;
      }
      m->volume = (int)volume;
    }
    else if (!strcmp(argv[i], "--background-play")) m->pause_unfocused = 0;
    else if (!strcmp(argv[i], "--no-audio")) m->no_audio = 1;
    else if (!strcmp(argv[i], "--verbose")) m->verbose = 1;
    else if (!strcmp(argv[i], "--trace")) { m->verbose = 1; m->hle_trace = 1; }
    else if (!strcmp(argv[i], "--scale") && i + 1 < argc) m->scale = atoi(argv[++i]);
    else if (!strcmp(argv[i], "--window") && i + 1 < argc) {
      int ww = 0, wh = 0;
      if (sscanf(argv[++i], "%dx%d", &ww, &wh) == 2 && ww >= 320 && wh >= 180) { m->win_w = ww; m->win_h = wh; }
    }
    else if (!strcmp(argv[i], "--fullscreen")) m->start_fullscreen = 1;
    else if (!strcmp(argv[i], "--no-hud")) m->start_hud = 0;
    else if (!strcmp(argv[i], "--frames") && i + 1 < argc) m->max_frames = atoi(argv[++i]);
    else if (!strcmp(argv[i], "--timeout") && i + 1 < argc) m->timeout_sec = atof(argv[++i]);
    else if (!strcmp(argv[i], "--route") && i+1 < argc) {
      if (!input_spec(m,argv[++i],0)) return 2;
    }
    else if (!strcmp(argv[i], "--pad") && i+1 < argc) {
      if (!input_spec(m,argv[++i],1)) return 2;
    }
    else if (!strcmp(argv[i], "--input") && i+1 < argc) {
      if (!input_file(m,argv[++i])) return 2;
    }
    else if (!strcmp(argv[i], "--record-input") && i+1 < argc) record_path = argv[++i];
    else if (!strcmp(argv[i], "--nickname") && i + 1 < argc) nickname = argv[++i];
    else if (!strcmp(argv[i], "--shots") && i + 1 < argc) {
      char buf[1024]; strncpy(buf, argv[++i], sizeof buf - 1); buf[sizeof buf - 1] = 0;
      for (char* t = strtok(buf, ","); t && m->shot_n < 64; t = strtok(NULL, ",")) m->shot_frames[m->shot_n++] = strtoull(t, NULL, 10);
    }
    else if (!strcmp(argv[i], "--shot-dir") && i + 1 < argc) m->shot_dir = argv[++i];
    else { fprintf(stderr, "Unknown option or missing value: %s\n", argv[i]); return 2; }
  }
  if (m->scale < 1 || m->scale > 8 || m->scale == 5 || m->scale == 7) {
    fprintf(stderr, "Choose scale 1,2,3,4,6 or 8\n");
    return 2;
  }
  snprintf(m->memstick_root, sizeof m->memstick_root, "%s", memstick);
  if (!parse_nickname(m, nickname)) {
    fprintf(stderr, "Use 1 to 8 UTF-16 units for the player name.\n");
    return 2;
  }
  if (strlen(memstick) >= 400) {
    fprintf(stderr, "Save root path too long.\n");
    return 2;
  }
  m->logf = fopen(log_path, "w");
  if (!m->logf) m->logf = stderr;
  if (record_path) {
    m->record = fopen(record_path, "wx");
    if (!m->record) { perror(record_path); return 2; }
    fputs("# FIELD BUTTONS LEN LX LY\n", m->record);
  }
  input_sample(m);
  if (m->shot_dir) mkdir(m->shot_dir, 0775);
  machine_log(m, "== Nimbus test host ULUS10064 Hunter x Hunter (kit07 + hashi-lib + Eye of Providence) ==\n");
  if (machine_load_program(m) != 0) { machine_fatal(m, "nimbus_psp_get_module failed"); goto done; }
  machine_log(m, "module %s version %s game %s entry=%08x gp=%08x module_info=%08x imports=%u entries=%u\n",
              m->mod->game_id, m->mod->core_version, m->prog->game_id, m->prog->entry_point, m->prog->gp,
              m->prog->module_info_addr, m->prog->import_count, m->prog->entry_count);
  if (!elf_path) elf_path = "work/ULUS10064.elf";
  if (machine_load_elf(m, elf_path) != 0) { machine_fatal(m, "ELF load failed"); goto done; }
  if (!iso_path) iso_path = "../iso_files/ULUS10064.iso";
  machine_open_io(m, iso_path);
  if (m->stop) goto done;
  ge_init(m);
  if (m->stop) goto done;

  // boot thread: module_start(args, argp)
  {
    uint32_t stacksize = 0x40000;
    uint32_t gsp_base = m->stack_next - stacksize;
    m->stack_next = gsp_base;
    HostThread* boot = machine_new_thread(m, m->prog->entry_point, 0, 0, 1, m->prog->gp, gsp_base + stacksize - 0x100);
    if (!boot) { machine_fatal(m, "no boot thread"); goto done; }
    boot->gstack_addr = gsp_base; boot->gstack_size = stacksize;
    uint32_t top = gsp_base + stacksize, k0 = top - 0x100;
    memset(gptr(m, gsp_base), 0xFF, stacksize);
    memset(gptr(m, k0), 0, 0x100);
    wr32(m, k0 + 0xc0, (uint32_t)boot->uid);
    wr32(m, k0 + 0xc8, gsp_base);
    wr32(m, k0 + 0xf8, 0xffffffffu); wr32(m, k0 + 0xfc, 0xffffffffu);
    wr32(m, gsp_base, (uint32_t)boot->uid);
    uint32_t sp = k0 - 64;
    boot->ctx.r[26] = k0; boot->ctx.r[28] = m->prog->gp; boot->ctx.r[29] = sp; boot->ctx.r[30] = sp;
    boot->ctx.r[31] = NIMBUS_PSP_PC_THREAD_EXIT;
    boot->ctx.r[4] = 0; boot->ctx.r[5] = 0;
    m->boot_thread = boot;
    machine_log(m, "boot thread uid=%x entry=%08x sp=%08x k0=%08x\n", boot->uid, m->prog->entry_point, sp, k0);
  }
  machine_schedule(m);

done:
  input_close(m);
  { uint64_t pic=0, sub=0, ref=0; ge_stats(m, &pic, &sub, &ref);
  if (getenv("OUTRUN_THREADS")) {
    for (int i = 0; i < HOST_MAX_THREADS; i++) { HostThread* t = &m->th[i]; if (!t->used) continue;
      machine_log(m, "[threads] uid=%x entry=%08x status=%d wait_kind=%d wait_obj=%x until=%llu prio=%d\n", t->uid, t->entry, t->status, t->wait_kind, (unsigned)t->wait_obj, (unsigned long long)t->wait_until_us, t->priority); }
    for (int i = 0; i < HOST_MAX_SEMA; i++) if (m->sema[i].used) machine_log(m, "[sema] uid=%x count=%d max=%d name=%s\n", m->sema[i].uid, m->sema[i].count, m->sema[i].max, m->sema[i].name);
  }
  machine_log(m, "== exit code=%d fields=%llu frames_drawn=%llu submitted=%llu refused=%llu ==\n",
              m->stop_code, (unsigned long long)m->fields,
              (unsigned long long)pic, (unsigned long long)sub, (unsigned long long)ref); }
  audio_shutdown(m);
  if (m->logf && m->logf != stderr) fclose(m->logf);
  m->logf = NULL;
  ge_shutdown(m);
  if (m->io) hashi_psp_io_destroy(m->io);
  if (m->hostfs) hashi_psp_hostfs_destroy(m->hostfs);
  if (m->disc) hashi_psp_disc_file_close(m->disc);
  return m->stop_code;
}

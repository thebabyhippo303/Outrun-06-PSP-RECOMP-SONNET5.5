/* ULUS10064 services, based on the Nimbus UNI, Ben 10 and Ratatouille ports. */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/stat.h>
#include <dirent.h>
#include <fcntl.h>
#include <errno.h>
#include <sys/statvfs.h>
#include "host.h"
#include "mpeg.h"
#include "hle_table.h"
#include "sas.h"
#include "audio.h"
#include "atrac.h"

typedef struct HFpl { int used, uid, base, next, block, blocks; } HFpl;
static HFpl h_fpl[32];

#define A0 (c->r[4])
#define A1 (c->r[5])
#define A2 (c->r[6])
#define A3 (c->r[7])
#define T0 (c->r[8])
#define T1 (c->r[9])

#define RET(v) do { c->r[2] = (uint32_t)(int32_t)(v); return NIMBUS_PSP_RUN; } while (0)
#define RET64(v) do { uint64_t _v = (uint64_t)(v); c->r[2] = (uint32_t)_v; c->r[3] = (uint32_t)(_v >> 32); return NIMBUS_PSP_RUN; } while (0)

#define KERR_NOSYS      0x80020001
#define KERR_ILLEGAL    0x800200D5
#define KERR_TIMEOUT    0x800200D3
#define KERR_SEMA_ZERO  0x800201A8
#define KERR_MBX_NOMSG  0x800201B0
#define KERR_NOTFOUND   0x80020198

enum { TH_DORMANT = 3 };

static HostMachine* hm(NimbusPspCtx* c) { return (HostMachine*)c->m; }

static int gstr(HostMachine* m, uint32_t a, char* out, size_t cap) {
  size_t i = 0;
  if (!out || !cap) return -1;
  if (a == 0) { out[0] = 0; return 0; }
  while (i + 1 < cap) {
    uint8_t ch = *gptr(m, a + (uint32_t)i);
    out[i] = (char)ch;
    if (!ch) return (int)i;
    i++;
  }
  out[cap - 1] = 0;
  return (int)i;
}

static void norm_path(char* p) {
  for (char* s = p; *s; s++) if (*s == '\\') *s = '/';
}


/* Semaphore semantics follow the PSP kernel: FIFO waiters, each with a need count; a signal hands the count to the head waiter(s)
 * at once, so a running thread cannot steal it. */
static uint64_t g_sema_seq;
static int sema_has_waiters(HostMachine* m, int uid) {
  for (int k = 0; k < HOST_MAX_THREADS; k++) if (m->th[k].used && m->th[k].status == TH_BLOCKED && m->th[k].wait_kind == W_SEMA && m->th[k].wait_obj == uid) return 1;
  return 0;
}
static void sema_handoff(HostMachine* m, HostSema* s) {
  for (;;) {
    HostThread* head = NULL;
    for (int k = 0; k < HOST_MAX_THREADS; k++) { HostThread* t = &m->th[k];
      if (t->used && t->status == TH_BLOCKED && t->wait_kind == W_SEMA && t->wait_obj == s->uid && (!head || t->wait_seq < head->wait_seq)) head = t; }
    if (!head || s->count < (int)head->wait_bits) return;
    s->count -= (int)head->wait_bits; head->sema_granted = 1; head->status = TH_READY; head->wait_kind = W_NONE;
  }
}

static void block_thread(HostMachine* m, int kind, int obj, uint32_t bits, int mode, uint64_t until) {
  HostThread* t = m->current;
  t->status = TH_BLOCKED;
  t->wait_kind = kind; t->wait_obj = obj; t->wait_bits = bits; t->wait_mode = mode; t->wait_until_us = until;
  machine_swap_to_sched(m);
}

/* ---------------- nested callbacks ---------------- */
void hle_run_guest_nested(NimbusPspCtx* c, uint32_t entry, uint32_t sentinel, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3) {
  HostMachine* m = hm(c);
  if (!entry || entry == 0xffffffffu) return;
  if (m->hle_trace) machine_log(m, "[nested] enter %08x sentinel %08x\n", entry, sentinel);
  NimbusPspCtx saved = *c;
  c->pc = entry;
  c->r[31] = sentinel;
  c->r[4] = a0; c->r[5] = a1; c->r[6] = a2; c->r[7] = a3;
  if (c->budget <= 0) c->budget = SLICE_BUDGET;
  int guard = 0;
  while (c->pc != sentinel && !m->stop && guard++ < 10000000) {
    nimbus_psp_game_dispatch(c);
    if (c->pc == sentinel) break;
    if (c->pc == NIMBUS_PSP_PC_HALT || c->pc == NIMBUS_PSP_PC_THREAD_EXIT) break;
  }
  uint32_t v0 = c->r[2], v1 = c->r[3];
  *c = saved;
  c->r[2] = v0; c->r[3] = v1;
}

void hle_invoke_callback(HostMachine* m, uint32_t cbid, uint32_t arg) {
  HostThread* t = m->current;
  HostCb* cb = NULL;
  for (int i = 0; i < HOST_MAX_CB; i++) if (m->cb[i].used && m->cb[i].uid == (int)cbid) { cb = &m->cb[i]; break; }
  if (!cb) return;
  if (!t) { if (m->pending_cb_n < HOST_MAX_CB) { m->pending_cb[m->pending_cb_n] = cbid; m->pending_cb_arg[m->pending_cb_n] = arg; m->pending_cb_n++; } return; }
  hle_run_guest_nested(&t->ctx, cb->entry, NIMBUS_PSP_PC_CALLBACK_RETURN, arg, cb->common, 0, 0);
}

static void run_pending_callbacks(HostMachine* m) {
  HostThread* t = m->current;
  if (!t) return;
  while (m->pending_cb_n > 0 && !m->stop) {
    uint32_t cbid = m->pending_cb[0];
    uint32_t arg = m->pending_cb_arg[0];
    memmove(m->pending_cb, m->pending_cb + 1, (m->pending_cb_n - 1) * 4);
    memmove(m->pending_cb_arg, m->pending_cb_arg + 1, (m->pending_cb_n - 1) * 4);
    m->pending_cb_n--;
    hle_invoke_callback(m, cbid, arg);
  }
}

void hle_init(HostMachine* m) { (void)m; }

/* ---------------- io helpers ---------------- */
/* guest stack free list (threads are created/destroyed often by the sound library) */
typedef struct GStackFree { uint32_t addr, size; } GStackFree;
static GStackFree g_gstack_free[64];
static int g_gstack_free_n;
void hle_free_gstack(HostMachine* m, uint32_t addr, uint32_t size) {
  (void)m;
  if (!addr || !size) return;
  if (g_gstack_free_n < 64) { g_gstack_free[g_gstack_free_n].addr = addr; g_gstack_free[g_gstack_free_n].size = size; g_gstack_free_n++; }
}
static int gstack_take(uint32_t size, uint32_t* addr) {
  for (int i = 0; i < g_gstack_free_n; i++) {
    if (g_gstack_free[i].size >= size) {
      *addr = g_gstack_free[i].addr;
      uint32_t sz = g_gstack_free[i].size;
      g_gstack_free[i] = g_gstack_free[--g_gstack_free_n];
      (void)sz;
      return 1;
    }
  }
  return 0;
}

static int32_t io_open_p(HostMachine* m, const char* p, uint32_t flags, uint32_t mode) {
  char tmp[512]; strncpy(tmp, p, sizeof tmp - 1); tmp[sizeof tmp - 1] = 0; norm_path(tmp);
  int32_t fd = hashi_psp_io_open(m->io, tmp, flags, mode, NULL);
  if (fd < 0) {
    // try uppercase path portion (ISO9660)
    char up[512]; strncpy(up, tmp, sizeof up - 1); up[sizeof up - 1] = 0;
    for (char* s = up; *s; s++) if (*s >= 'a' && *s <= 'z') *s = (char)(*s - 32);
    fd = hashi_psp_io_open(m->io, up, flags, mode, NULL);
  }
  return fd;
}

static int64_t async_res[128];
static int async_done[128];
static int async_cmd[128];
static int async_ready(int fd) { return fd >= 0 && fd < 128 && async_done[fd]; }


/* ---------------- savedata utility (memory stick store under m->memstick_root/SAVEDATA) ---------------- */
typedef struct SavState { int status, polls, updates; uint32_t params, mode; } SavState;
static SavState sav_state;
static int osk_status, osk_polls, osk_updates; static uint32_t osk_params;
static int ram_span(uint32_t a, uint32_t size) {
  a &= NIMBUS_PSP_ADDR_MASK;
  return a >= 0x08000000u && a < 0x0a000000u && size <= 0x0a000000u-a;
}

static int sav_name(const char* name) {
  return *name && name[0] != '.' &&
         name[strspn(name, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-.")] == '\0';
}

static int sav_slot(HostMachine* m, const char* game, const char* name, int create) {
  if (strcmp(game, "ULUS10064") || !sav_name(name)) return -1;
  char folder[48];
  snprintf(folder, sizeof folder, "%s%s", game, name);
  int d = open(m->memstick_root, O_RDONLY|O_DIRECTORY|O_CLOEXEC);
  const char* parts[] = {"SAVEDATA", folder};
  for (unsigned i = 0; i != 2 && d >= 0; ++i) {
    if (create && mkdirat(d, parts[i], 0700) && errno != EEXIST) { close(d); return -1; }
    int next = openat(d, parts[i], O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
    close(d);
    d = next;
  }
  return d;
}

/* Finish the new file before swapping it into place. On filesystems with
 * hard links, keep the preceding complete save as DATA.BIN.bak. */
static int sav_commit(int dir, const char* file, const uint8_t* data, size_t size) {
  char temp[64], backup[64], old[64];
  snprintf(temp, sizeof temp, ".pending-%ld", (long)getpid());
  snprintf(backup, sizeof backup, "%s.bak", file);
  snprintf(old, sizeof old, ".previous-%ld", (long)getpid());
  int fd = openat(dir, temp, O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC, 0600);
  if (fd < 0) return -1;
  size_t n = 0;
  while (n < size) {
    ssize_t w = write(fd, data+n, size-n);
    if (w < 0 && errno == EINTR) continue;
    if (w <= 0) break;
    n += (size_t)w;
  }
  int ok = n == size && fsync(fd) == 0;
  if (close(fd)) ok = 0;
  struct stat st;
  if (ok && !fstatat(dir, file, &st, AT_SYMLINK_NOFOLLOW)) {
    if (!S_ISREG(st.st_mode)) ok = 0;
    else if (st.st_size == (off_t)size && !linkat(dir, file, dir, old, 0)) {
      if (renameat(dir, old, dir, backup)) unlinkat(dir, old, 0);
    }
  }
  if (!ok || renameat(dir, temp, dir, file)) {
    unlinkat(dir, temp, 0);
    return -1;
  }
  fsync(dir);
  return 0;
}

static void sav_size_kb(HostMachine* m, uint32_t dest, uint32_t kb) {
  wr32(m, dest, kb);
  char text[8] = {0};
  snprintf(text, sizeof text, "%u %s", kb < 1024 ? kb : kb/1024, kb < 1024 ? "KB" : "MB");
  memcpy(gptr(m, dest + 4), text, sizeof text);
}

static uint32_t sav_size(HostMachine* m, uint32_t params) {
  uint32_t info = rd32(m, params + 0x5fc);
  if (!ram_span(info, 60)) return 0x80110327u;
  struct statvfs fs;
  if (statvfs(m->memstick_root, &fs)) return 0x80110321u;
  uint64_t blocks = ((uint64_t)fs.f_bavail * fs.f_frsize) >> 15;
  if (blocks > 2048) blocks = 2048; // same 64 MiB cap as the virtual stick
  uint64_t needed = 0;
  for (unsigned group = 0; group < 2; ++group) {
    uint32_t n = rd32(m, info + group * 4), entry = rd32(m, info + 8 + group * 4);
    if (n > 64 || (n && !ram_span(entry, n*24))) return 0x80110327u;
    for (unsigned i = 0; i < n; ++i, entry += 24) {
      uint64_t bytes = rd32(m,entry) + ((uint64_t)rd32(m,entry+4) << 32);
      if (bytes > (1ull << 32)) return 0x80110323u;
      needed += (bytes + (group ? 0 : 16) + 32767) >> 15;
    }
  }
  wr32(m, info + 16, 32768);
  wr32(m, info + 20, (uint32_t)blocks);
  sav_size_kb(m, info + 24, (uint32_t)blocks * 32);
  uint32_t missing = needed > blocks ? (uint32_t)(needed-blocks) * 32 : 0;
  sav_size_kb(m, info + 36, missing);
  sav_size_kb(m, info + 48, missing); // replacing a slot still stages a full file
  return 0;
}

/* A minimal PSF (PARAM.SFO): CATEGORY, PARENTAL_LEVEL, SAVEDATA_DETAIL, SAVEDATA_DIRECTORY, SAVEDATA_TITLE, TITLE, keys in sorted order. */
static size_t sfo_build(uint8_t* out, size_t cap, const char* title, const char* stitle, const char* detail, const char* dir, uint32_t parental) {
  struct { const char* key; uint16_t fmt; uint32_t max; const char* str; } K[6] = {
    { "CATEGORY", 0x204, 4, "MS" }, { "PARENTAL_LEVEL", 0x404, 4, NULL }, { "SAVEDATA_DETAIL", 0x204, 1024, detail },
    { "SAVEDATA_DIRECTORY", 0x204, 64, dir }, { "SAVEDATA_TITLE", 0x204, 128, stitle }, { "TITLE", 0x204, 128, title } };
  size_t keys = 20 + 6 * 16, klen = 0, dlen = 0;
  for (int i = 0; i < 6; i++) { klen += strlen(K[i].key) + 1; dlen += K[i].max; }
  klen = (klen + 3) & ~(size_t)3;
  size_t total = keys + klen + dlen;
  if (total > cap) return 0;
  memset(out, 0, total);
  uint32_t hdr[5] = { 0x46535000u, 0x101, (uint32_t)keys, (uint32_t)(keys + klen), 6 }; memcpy(out, hdr, 20);
  size_t ko = 0, dof = 0;
  for (int i = 0; i < 6; i++) {
    uint8_t* e = out + 20 + 16 * i; uint8_t* v = out + keys + klen + dof; size_t n;
    if (K[i].str) { n = strlen(K[i].str) + 1; if (n > K[i].max) n = K[i].max; memcpy(v, K[i].str, n - 1); } else { memcpy(v, &parental, 4); n = 4; }
    e[0] = (uint8_t)ko; e[1] = (uint8_t)(ko >> 8); e[2] = (uint8_t)K[i].fmt; e[3] = (uint8_t)(K[i].fmt >> 8);
    uint32_t w[3] = { (uint32_t)n, K[i].max, (uint32_t)dof }; memcpy(e + 4, w, 12);
    memcpy(out + keys + ko, K[i].key, strlen(K[i].key) + 1); ko += strlen(K[i].key) + 1; dof += K[i].max;
  }
  return total;
}
static void sav_do_operation(HostMachine* m) {
  uint32_t p = sav_state.params, mode = sav_state.mode;
  if (!p) return;
  char game[16], save[24], file[16];
  gstr(m, p + 0x3C, game, 13); gstr(m, p + 0x4C, save, 20); gstr(m, p + 0x64, file, 13);
  uint32_t dataBuf = rd32(m, p + 0x74), bufSize = rd32(m, p + 0x78), dataSize = rd32(m, p + 0x7C);
  if (mode == 11) {
    /* LIST: enumerate save folders named <game><saveName> matching the saveName pattern. */
    uint32_t il = rd32(m, p + 0x5F4);
    if (il) {
      uint32_t maxn = rd32(m, il), ents = rd32(m, il + 8);
      char pat[24]; size_t pl = 0;
      for (; save[pl] && save[pl] != '*' && save[pl] != '<' && pl < 23; pl++) pat[pl] = save[pl];
      pat[pl] = 0;
      int n = 0;
      char gdir[600]; snprintf(gdir, sizeof gdir, "%s/SAVEDATA", m->memstick_root);
      DIR* d = opendir(gdir);
      struct dirent* de;
      while (d && (de = readdir(d)) && n < (int)maxn) {
        if (de->d_name[0] == '.') continue;
        if (strncmp(de->d_name, game, strlen(game))) continue;
        const char* suffix = de->d_name + strlen(game);
        if (pl && strncmp(suffix, pat, pl)) continue;
        if (maxn && ents) {
          uint32_t eaddr = ents + (uint32_t)n * 72u;
          memset(gptr(m, eaddr), 0, 72);
          wr32(m, eaddr, 0x11FFu);
          strncpy((char*)gptr(m, eaddr + 52), suffix, 19);
        }
        n++;
      }
      if (d) closedir(d);
      wr32(m, il + 4, (uint32_t)n);
    }
    wr32(m, p + 0x1C, 0);
    machine_log(m, "[savedata] LIST game='%s' save='%s' -> done\n", game, save);
    return;
  }
  if (mode == 12) {
    /* FILES: list the files of one slot. fileList = {max[3], result[3], entries*[3]} for secure, normal and system files; each entry is
     * 80 bytes (mode 0x21ff, size at +8, name at +64). A slot that does not exist answers RW_NO_DATA, which the game expects on a fresh stick. */
    uint32_t fl = rd32(m, p + 0x5F8), res = 0;
    int dir = ram_span(fl, 36) && sav_name(save) && !strcmp(game, "ULUS10064") ? sav_slot(m, game, save, 0) : -2;
    if (dir == -2) res = 0x80110328u;                         /* RW_PARAM */
    else if (dir < 0) res = 0x80110327u;                      /* RW_NO_DATA */
    else {
      uint32_t maxn = rd32(m, fl), ents = rd32(m, fl + 24), n = 0;
      wr32(m, fl + 12, 0); wr32(m, fl + 16, 0); wr32(m, fl + 20, 0);
      DIR* d = fdopendir(dir);
      struct dirent* de;
      /* classes: 0 secure (named in .secure, or written by the save modes), 1 normal, 2 system (PARAM.SFO and the optional images) */
      uint32_t cnt[3] = {0, 0, 0}, mx[3] = { rd32(m, fl), rd32(m, fl + 4), rd32(m, fl + 8) }, eb[3] = { rd32(m, fl + 24), rd32(m, fl + 28), rd32(m, fl + 32) };
      char sec[1024] = {0}; int sf = openat(dirfd(d), ".secure", O_RDONLY|O_CLOEXEC);
      if (sf >= 0) { ssize_t k = read(sf, sec, sizeof sec - 1); if (k < 0) k = 0; sec[k] = 0; close(sf); }
      (void)maxn; (void)ents; (void)n;
      /* collect names first: the stick lists a directory in name order */
      char names[128][16]; int nn = 0;
      while (d && (de = readdir(d)) && nn < 128) { if (de->d_name[0] != '.' && strlen(de->d_name) <= 15 && !strstr(de->d_name, ".bak")) strcpy(names[nn++], de->d_name); }
      for (int a = 1; a < nn; a++) for (int b = a; b > 0 && strcmp(names[b - 1], names[b]) > 0; b--) { char t[16]; strcpy(t, names[b]); strcpy(names[b], names[b - 1]); strcpy(names[b - 1], t); }
      for (int ni = 0; d && ni < nn; ni++) {
        struct dirent fake; strcpy(fake.d_name, names[ni]); de = &fake;
        struct stat st; if (fstatat(dirfd(d), de->d_name, &st, AT_SYMLINK_NOFOLLOW) || !S_ISREG(st.st_mode)) continue;
        int sys = !strcmp(de->d_name, "PARAM.SFO") || !strcmp(de->d_name, "ICON0.PNG") || !strcmp(de->d_name, "ICON1.PMF") || !strcmp(de->d_name, "PIC1.PNG") || !strcmp(de->d_name, "SND0.AT3");
        char key[40]; snprintf(key, sizeof key, "\n%s\n", de->d_name); char hay[1040]; snprintf(hay, sizeof hay, "\n%s", sec);
        int k = sys ? 2 : strstr(hay, key) ? 0 : 1;
        if (cnt[k] >= mx[k] || !ram_span(eb[k] + cnt[k] * 80u, 80)) continue;
        uint32_t ea = eb[k] + cnt[k]++ * 80u; memset(gptr(m, ea), 0, 80);
        wr32(m, ea, 0x21ff); wr32(m, ea + 8, (uint32_t)st.st_size); wr32(m, ea + 12, (uint32_t)((uint64_t)st.st_size >> 32));
        strncpy((char*)gptr(m, ea) + 64, de->d_name, 15);
      }
      if (d) closedir(d); else close(dir);
      wr32(m, fl + 12, cnt[0]); wr32(m, fl + 16, cnt[1]); wr32(m, fl + 20, cnt[2]);
      machine_log(m, "[savedata] FILES secure=%u normal=%u system=%u\n", cnt[0], cnt[1], cnt[2]);
    }
    if (!res) wr32(m, p + 0x34, 1021);   /* the bind field the firmware leaves after a successful listing */
    wr32(m, p + 0x1C, res);
    machine_log(m, "[savedata] FILES game='%s' save='%s' -> result=%08x\n", game, save, res);
    return;
  }
  if (mode >= 13 && mode <= 20) {
    /* Data modes. 13/14 MAKEDATA(SECURE): create the slot if needed and write one file; 17/18 WRITEDATA(SECURE): the slot must exist;
     * 15/16 READDATA(SECURE); 19/20 ERASE(SECURE). A secure file's name is kept in the slot's .secure list so FILES can class it. */
    uint32_t res = 0;
    int make = mode == 13 || mode == 14, secure = (mode & 1) != 0, rd = mode == 15 || mode == 16, er = mode >= 19;
    if (!sav_name(save) || (*file && !sav_name(file)) || strcmp(game, "ULUS10064") || dataSize > bufSize) res = 0x80110328u;
    else {
      int dir = sav_slot(m, game, save, make);
      if (dir < 0) res = 0x80110327u;                                   /* RW_NO_DATA */
      else {
        struct stat st;
        if (rd) {
          int fd = *file ? openat(dir, file, O_RDONLY|O_NOFOLLOW|O_CLOEXEC) : -1;
          if (fd < 0 || fstat(fd, &st) || !S_ISREG(st.st_mode)) res = 0x80110329u;   /* RW_FILE_NOT_FOUND */
          else {
            uint32_t n = (uint32_t)st.st_size < bufSize ? (uint32_t)st.st_size : bufSize;
            if (n && (!ram_span(dataBuf, n) || read(fd, gptr(m, dataBuf), n) != (ssize_t)n)) res = 0x80110328u;
            else wr32(m, p + 0x7C, n);
          }
          if (fd >= 0) close(fd);
        } else if (er) {
          if (!*file || unlinkat(dir, file, 0)) res = 0x80110329u;
        } else {
          if (*file && (!ram_span(dataBuf, dataSize) || sav_commit(dir, file, gptr(m, dataBuf), dataSize))) res = 0x80110326u;   /* RW_DATA_BROKEN */
          if (!res) {
            /* the secure list: one name per line */
            char list[1024] = {0}; int lf = openat(dir, ".secure", O_RDONLY|O_CLOEXEC);
            if (lf >= 0) { ssize_t k = read(lf, list, sizeof list - 1); if (k < 0) k = 0; list[k] = 0; close(lf); }
            char out[1100] = {0}; int has = 0;
            for (char* sv = NULL, *ln = strtok_r(list, "\n", &sv); ln; ln = strtok_r(NULL, "\n", &sv)) {
              if (!strcmp(ln, file)) { has = 1; if (!secure) continue; }
              strncat(out, ln, 30); strcat(out, "\n");
            }
            if (secure && !has && *file) { strncat(out, file, 30); strcat(out, "\n"); }
            int wf = openat(dir, ".secure", O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC, 0600);
            if (wf >= 0) { if (write(wf, out, strlen(out)) < 0) {} close(wf); }
            /* PARAM.SFO: a small standard PSF so the slot reads like a real save */
            char title[130], stitle[130], detail[260], sdir[40];
            gstr(m, p + 0x80, title, sizeof title); gstr(m, p + 0x100, stitle, sizeof stitle); gstr(m, p + 0x180, detail, sizeof detail);
            snprintf(sdir, sizeof sdir, "%s%s", game, save);
            uint8_t sfo[2048]; size_t sn = sfo_build(sfo, sizeof sfo, title, stitle, detail, sdir, rd32(m, p + 0x580) & 0xff);
            if (sn && fstatat(dir, "PARAM.SFO", &st, 0) != 0) sav_commit(dir, "PARAM.SFO", sfo, sn);
            /* optional images and sound of the save, each a {buffer, bufferSize, size} triple in the parameter block */
            static const struct { uint32_t off; const char* name; } ex[4] = { { 0x584, "ICON0.PNG" }, { 0x594, "ICON1.PMF" }, { 0x5A4, "PIC1.PNG" }, { 0x5B4, "SND0.AT3" } };
            for (int xi = 0; xi < 4; xi++) {
              uint32_t eb = rd32(m, p + ex[xi].off), es = rd32(m, p + ex[xi].off + 4), ez = rd32(m, p + ex[xi].off + 8);
              if (eb && ez && ez <= es && ez < (4u << 20) && ram_span(eb, ez)) sav_commit(dir, ex[xi].name, gptr(m, eb), ez);
            }
          }
        }
        close(dir);
      }
    }
    wr32(m, p + 0x1C, res);
    machine_log(m, "[savedata] DATA mode=%u game='%s' save='%s' file='%s' size=%u -> result=%08x\n", mode, game, save, file, dataSize, res);
    return;
  }
  uint32_t result = 0;
  int loading = mode == 0 || mode == 2 || mode == 4;
  int writing = mode == 1 || mode == 3 || mode == 5;
  if (mode == 22) {
    result = sav_size(m, p);
  } else if (!sav_name(file) || strcmp(game, "ULUS10064")) {
    result = loading ? 0x80110308u : 0x80110388u;
  } else if (loading) {
    int fd = -1;
    uint32_t list = mode == 4 ? rd32(m,p+0x60) : 0;
    for (int i = 0; i < (list ? 99 : 1); ++i) {
      if (list) {
        if (!ram_span(list + i*20, 20)) break;
        gstr(m, list + i*20, save, 20);
        if (!*save) break;
      }
      int dir = sav_slot(m, game, save, 0);
      if (dir < 0) continue;
      fd = openat(dir, file, O_RDONLY|O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC);
      close(dir);
      if (fd >= 0) break;
    }
    if (fd < 0) result = 0x80110306u;
    else {
      struct stat st;
      if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_size <= 0 ||
          st.st_size > bufSize || (dataSize && st.st_size != dataSize) ||
          !ram_span(dataBuf, (uint32_t)st.st_size) ||
          read(fd, gptr(m, dataBuf), st.st_size) != st.st_size) {
        result = 0x80110308u;
      } else {
        if (mode == 4) snprintf((char*)gptr(m,p+0x4c), 20, "%s", save);
        wr32(m, p+0x7c, (uint32_t)st.st_size);
      }
      close(fd);
    }
  } else if (writing) {
    if (!dataSize || dataSize > bufSize || !ram_span(dataBuf, dataSize)) result = 0x80110388u;
    else {
      int dir = sav_slot(m, game, save, 1);
      if (dir < 0 || sav_commit(dir, file, gptr(m,dataBuf), dataSize)) result = 0x80110385u;
      if (dir >= 0) close(dir);
    }
  } else if (mode == 9 || mode == 7 || mode == 10) {
    int dir = sav_slot(m, game, save, 0);
    if (dir < 0 || unlinkat(dir, file, 0)) result = 0x80110306u;
    if (dir >= 0) close(dir);
  } else {
    result = 0x80110306u;
  }
  wr32(m, p + 0x1C, result);
  machine_log(m, "[savedata] op mode=%u game='%s' save='%s' file='%s' -> result=%08x size=%u\n", sav_state.mode, game, save, file, result, rd32(m, p + 0x7C));
}


/* ---------------- sceAtrac3plus high-level streaming (real decode via host/atrac.c) ---------------- */
typedef struct AtState {
  int used; int codec; uint32_t srcbuf, srcsize, filesize, dataoff, datasize, frame, spf;
  uint32_t endsample, delay, loopstart, loopend, hasloop, loopnum;
  uint32_t loaded, filepos, vdec, sample; int stream, done, ch;
  uint32_t sampleRate;
  AtracDecoder* dec;
  int16_t* decbuf;      /* one decoded packet (spf frames x ch) */
  int64_t decPkt;       /* packet index currently in decbuf, -1 = none */
} AtState;
static AtState at_st[8];
static uint32_t at_rd32(HostMachine* m, uint32_t a) { return rd32(m, a); }
static uint16_t at_rd16(HostMachine* m, uint32_t a) { return rd16(m, a); }
static int atrac_parse(HostMachine* m, AtState* st, uint32_t buf, uint32_t size) {
  if (!buf || size < 12) return 0;
  uint8_t* b = gptr(m, buf);
  uint32_t lim = size < 0x2000 ? size : 0x2000;
  if (memcmp(b, "RIFF", 4) || memcmp(b + 8, "WAVE", 4)) return 0;
  uint32_t filesize = at_rd32(m, buf + 4) + 8, p = 12, codec = 0, ch = 0, frame = 0, have = 0;
  while (p + 8 <= lim) {
    uint32_t ck = at_rd32(m, buf + p), n = at_rd32(m, buf + p + 4), d = p + 8;
    if (ck == 0x20746d66u && d + 16 <= lim) {
      uint32_t tag = at_rd16(m, buf + d); ch = at_rd16(m, buf + d + 2); frame = at_rd16(m, buf + d + 12);
      st->sampleRate = at_rd32(m, buf + d + 4);
      codec = (tag == 0x0270u) ? 0x1001u : (tag == 0xFFFEu ? 0x1000u : 0);
    } else if (ck == 0x74636166u && d + 4 <= lim) {
      st->endsample = at_rd32(m, buf + d);
      if (n >= 8 && d + 8 <= lim) st->delay = at_rd32(m, buf + d + 4);
    } else if (ck == 0x6c706d73u && d + 52 <= lim) {
      if (at_rd32(m, buf + d + 28)) { st->hasloop = 1; st->loopstart = at_rd32(m, buf + d + 44); st->loopend = at_rd32(m, buf + d + 48); }
    } else if (ck == 0x61746164u) {
      st->dataoff = d; st->datasize = n; have = 1; break;
    }
    p = d + n + (n & 1u);
  }
  if (!codec || !ch || ch > 2 || !frame || !have) return 0;
  st->codec = codec; st->ch = ch; st->frame = frame; st->filesize = filesize;
  st->spf = (codec == 0x1000u) ? 2048u : 1024u;
  return 1;
}
static int atrac_set_data(HostMachine* m, uint32_t buf, uint32_t size) {
  int id = -1;
  for (int i = 0; i < 8; i++) if (!at_st[i].used) { id = i; break; }
  if (id < 0) return 0x80630003;
  AtState st; memset(&st, 0, sizeof st);
  if (!atrac_parse(m, &st, buf, size)) {
    machine_log(m, "[atrac] parse FAIL buf=%08x size=%x head=%08x %08x %08x %08x %08x %08x %08x %08x\n", buf, size,
                rd32(m, buf), rd32(m, buf+4), rd32(m, buf+8), rd32(m, buf+12), rd32(m, buf+16), rd32(m, buf+20), rd32(m, buf+24), rd32(m, buf+28));
    return 0x80630006;
  }
  st.used = 1; st.srcbuf = buf; st.srcsize = size;
  st.loaded = size < st.filesize ? size : st.filesize;
  st.filepos = st.loaded; st.vdec = st.dataoff; st.stream = size < st.filesize;
  st.decPkt = -1;
  at_st[id] = st;
  machine_log(m, "[atrac] set id=%d codec=%x ch=%u frame=%u spf=%u filesize=%u datasize=%u stream=%d end=%u delay=%u\n",
              id, st.codec, st.ch, st.frame, st.spf, st.filesize, st.datasize, st.stream, st.endsample, st.delay);
  return id;
}
static uint32_t atrac_end_sample(HostMachine* m, AtState* st) {
  (void)m;
  if (st->endsample) return st->endsample;
  return (st->datasize / st->frame) * st->spf - st->delay;
}
static uint32_t atrac_pend(HostMachine* m, AtState* st) {
  if (st->hasloop && st->loopnum != 0) return st->loopend + 1;
  return atrac_end_sample(m, st);
}
static uint32_t atrac_loop_start_off(HostMachine* m, AtState* st) {
  uint32_t fr = (st->loopstart + st->delay) / st->spf;
  return st->dataoff + fr * st->frame;
}
static uint32_t atrac_data_end(AtState* st) { return st->dataoff + st->datasize; }
static uint32_t atrac_file_left(HostMachine* m, AtState* st) {
  uint32_t lim = (st->hasloop && st->loopnum != 0) ? (st->loopend + 1 > atrac_data_end(st) ? atrac_data_end(st) + 0 : st->dataoff + (((st->loopend + 1 + st->delay) / st->spf) * st->frame)) : atrac_data_end(st);
  uint32_t fp = st->filepos;
  if (st->hasloop && st->loopnum != 0 && fp >= lim) return lim - atrac_loop_start_off(m, st);
  return fp < lim ? lim - fp : 0;
}
static int atrac_stream_info(HostMachine* m, uint32_t id, uint32_t wptr_a, uint32_t wr_a, uint32_t ro_a) {
  if (id >= 8 || !at_st[id].used) return 0x80630005;
  AtState* st = &at_st[id];
  uint32_t wptr = st->srcbuf, wr = 0, rp = st->filesize;
  if (st->stream) {
    uint32_t used = st->loaded > st->vdec ? st->loaded - st->vdec : 0;
    uint32_t space = st->srcsize > used ? st->srcsize - used : 0;
    uint32_t at = st->loaded % (st->srcsize ? st->srcsize : 1);
    wptr = st->srcbuf + at;
    wr = space < st->srcsize - at ? space : st->srcsize - at;
    uint32_t fl = atrac_file_left(m, st); if (wr > fl) wr = fl;
    rp = st->filepos;
    if (st->hasloop && st->loopnum != 0) {
      uint32_t lim = st->dataoff + (((st->loopend + 1 + st->delay) / st->spf) * st->frame);
      if (lim > atrac_data_end(st)) lim = atrac_data_end(st);
      if (rp >= lim) rp = atrac_loop_start_off(m, st);
    }
  }
  if (wptr_a) wr32(m, wptr_a, wptr);
  if (wr_a) wr32(m, wr_a, wr);
  if (ro_a) wr32(m, ro_a, rp);
  return 0;
}
static int atrac_add_stream(HostMachine* m, uint32_t id, uint32_t n) {
  if (id >= 8 || !at_st[id].used) return 0x80630005;
  AtState* st = &at_st[id];
  if (!st->stream) return 0x80630009;
  if (n > atrac_file_left(m, st)) return 0x80630018;
  st->filepos += n;
  if (st->hasloop && st->loopnum != 0) {
    uint32_t lim = st->dataoff + (((st->loopend + 1 + st->delay) / st->spf) * st->frame);
    if (lim > atrac_data_end(st)) lim = atrac_data_end(st);
    if (st->filepos >= lim) st->filepos = atrac_loop_start_off(m, st);
  }
  st->loaded += n;
  return 0;
}
static int32_t atrac_remain(HostMachine* m, uint32_t id) {
  if (id >= 8 || !at_st[id].used) return 0;
  AtState* st = &at_st[id];
  if (!st->stream) return -1;
  if (st->done) return -2;
  uint32_t have = st->loaded, v = st->vdec;
  if (have > v) return (int32_t)((have - v) / st->frame);
  return 0;
}
/* ---- real packet decoding into st->decbuf (one packet) ---- */
static int atrac_ensure_packet(HostMachine* m, AtState* st, uint32_t pktIdx) {
  if (st->decbuf && st->decPkt == (int64_t)pktIdx) return 1;
  if (!st->dec) {
    st->dec = atrac_decoder_create(st->codec, st->ch, st->sampleRate ? (int)st->sampleRate : 44100, (int)st->frame);
    if (!st->dec) { static int lg0 = 0; if (lg0++ < 5) machine_log(m, "[atrac] decoder create FAILED (libavcodec unavailable?)\n"); return 0; }
    if (!st->decbuf) st->decbuf = malloc(sizeof(int16_t) * 2048 * 2);
    if (!st->decbuf) return 0;
    st->decPkt = -1;
  }
  int seq = (st->decPkt == (int64_t)pktIdx - 1);
  uint32_t start;
  if (seq) {
    start = pktIdx;
  } else {
    atrac_decoder_flush(st->dec);
    start = pktIdx > 1 ? pktIdx - 1 : 0;
  }
  uint8_t* pkt = malloc(st->frame ? st->frame : 2048);
  if (!pkt) return 0;
  int ok = 0;
  for (uint32_t pi = start; pi <= pktIdx; pi++) {
    uint32_t fileOff = st->dataoff + pi * st->frame;
    if (st->stream) {
      uint32_t ringOff = fileOff % (st->srcsize ? st->srcsize : 1);
      uint32_t first = st->frame < st->srcsize - ringOff ? st->frame : st->srcsize - ringOff;
      memcpy(pkt, gptr(m, st->srcbuf + ringOff), first);
      if (first < st->frame) memcpy(pkt + first, gptr(m, st->srcbuf), st->frame - first);
    } else {
      memcpy(pkt, gptr(m, st->srcbuf + fileOff), st->frame);
    }
    int got = atrac_decoder_decode(st->dec, pkt, (int)st->frame, st->decbuf, st->ch, 2048);
    if (got < 0) { ok = 0; break; }
    if (got == 0 && pi == pktIdx) memset(st->decbuf, 0, sizeof(int16_t) * 2048 * 2);
    st->decPkt = (int64_t)pi;
    ok = 1;
  }
  free(pkt);
  return ok;
}

static int atrac_decode(HostMachine* m, uint32_t id, uint32_t out, uint32_t outn, uint32_t outend, uint32_t outrem) {
  static int dec_log = 0;
  if (id >= 8 || !at_st[id].used) return 0x80630005;
  AtState* st = &at_st[id];
  if (dec_log < 60 || (st->done == 0 && st->sample + 2048 >= atrac_pend(m, st))) {
    machine_log(m, "[atrac] Decode id=%u sample=%u/%u outN=%u done=%d stream=%d vdec=%u loaded=%u ret=%08x\n", id, st->sample, atrac_pend(m, st), outn?rd32(m,outn):0, st->done, st->stream, st->vdec, st->loaded, 0);
    dec_log++;
  }
  if (st->done) {
    if (outn) wr32(m, outn, 0);
    if (outend) wr32(m, outend, 1);
    if (outrem) wr32(m, outrem, (uint32_t)-2);
    return 0x80630024;
  }
  uint32_t fr = (st->sample + st->delay) / st->spf;
  uint32_t v = st->stream ? st->vdec : (st->dataoff + fr * st->frame);
  if (st->stream && v + st->frame > st->loaded) {
    if (outn) wr32(m, outn, 0);
    if (outend) wr32(m, outend, 0);
    if (outrem) wr32(m, outrem, (uint32_t)atrac_remain(m, id));
    return 0x80630023;
  }
  uint32_t pend = atrac_pend(m, st);
  uint32_t fend = (fr + 1) * st->spf - st->delay;
  uint32_t e = fend < pend ? fend : pend;
  uint32_t n = e > st->sample ? e - st->sample : 0;
  if (n && out && n <= 4096) {
    if (atrac_ensure_packet(m, st, fr)) {
      uint32_t offInPkt = (st->sample + st->delay) - fr * st->spf;
      uint32_t canCopy = st->spf - offInPkt;
      uint32_t cpy = n < canCopy ? n : canCopy;
      memcpy(gptr(m, out), st->decbuf + (size_t)offInPkt * (size_t)st->ch, (size_t)cpy * (size_t)st->ch * 2);
      if (cpy < n) memset(gptr(m, out + cpy * (uint32_t)st->ch * 2), 0, (n - cpy) * (uint32_t)st->ch * 2);
    } else {
      memset(gptr(m, out), 0, n * (uint32_t)((st->ch > 0 ? st->ch : 1)) * 2u);
    }
  }
  st->sample += n;
  if (st->stream) st->vdec += st->frame;
  uint32_t finish = 0;
  if (st->sample >= pend) {
    if (st->hasloop && st->loopnum != 0) {
      st->sample = st->loopstart;
      if (st->stream) { st->vdec = atrac_loop_start_off(m, st); st->loaded = st->vdec; st->filepos = st->vdec; st->stream = st->srcsize < st->filesize; }
    } else { st->done = 1; finish = 1; }
  }
  if (outn) wr32(m, outn, n);
  if (outend) wr32(m, outend, finish);
  if (outrem) wr32(m, outrem, (uint32_t)atrac_remain(m, id));
  return 0;
}

/* HLE call entry */
int hle_call(NimbusPspCtx* c, uint32_t nid) {
  HostMachine* m = hm(c);
  const HleImport* imp = NULL;
  uint32_t stub = c->pc;
  for (int i = 0; i < kHleImportCount; i++) if (kHleImports[i].stub == stub) { imp = &kHleImports[i]; break; }
  if (!imp) for (int i = 0; i < kHleImportCount; i++) if (kHleImports[i].nid == nid) { imp = &kHleImports[i]; break; }
  if (!imp) { machine_log(m, "[hle] unknown nid %08x at pc %08x\n", nid, stub); c->r[2] = 0; return NIMBUS_PSP_RUN; }
  HleId id = imp->id;
  if (m->hle_trace) machine_log(m, "[hle] %s.%s(0x%08x, 0x%08x, 0x%08x, 0x%08x) pc=%08x t=%x\n",
                                imp->lib, imp->name, A0, A1, A2, A3, stub, m->current ? m->current->uid : 0);
  if (m->hle_trace && id == H_sceKernelWaitSemaCB) machine_log(m, "   WaitSemaCB caller_ra=%08x\n", c->r[31]);
  switch (id) {
  case H_sceKernelExtendThreadStack: {
    const uint32_t bytes = (A0 + 0xffu) & ~0xffu, entry=A1, arg=A2;
    if (A0<0x200 || bytes<A0 || !entry) RET(0x800201B7);
    uint32_t base;
    if (!gstack_take(bytes,&base)) {
      if (bytes>m->stack_next || m->stack_next-bytes<m->heap_next) RET(0x800200D9);
      base=m->stack_next-=bytes;
    }
    const uint32_t sp=c->r[29];
    c->r[29]=base+bytes-64;
    hle_run_guest_nested(c,entry,NIMBUS_PSP_PC_CALLBACK_RETURN,arg,0,0,0);
    c->r[29]=sp;
    hle_free_gstack(m,base,bytes);
    return NIMBUS_PSP_RUN;
  }
  case H_sceCtrlSetSamplingCycle: {
    static uint32_t cycle;
    uint32_t old=cycle;
    if (A0 && (A0<5555 || A0>20000)) RET(0x800001FE);
    cycle=A0; RET(old);
  }
  case H_SysMemUserForUser_nid_358ca1bb: m->sdk_version=A0; RET(0);


  /* ======================= ThreadManForUser ======================= */
  case H_sceKernelCreateThread: {
    char name[64]; gstr(m, A0, name, sizeof name);
    uint32_t entry = A1; int prio = (int)A2; uint32_t stacksize = A3;
    if (stacksize < 0x1000) stacksize = 0x4000;
    stacksize = (stacksize + 0xfff) & ~0xfffu;
    uint32_t gsp_base;
    if (gstack_take(stacksize, &gsp_base)) { /* reused */ }
    else {
      if (stacksize > m->stack_next || m->stack_next - stacksize < m->heap_next + 0x400u) { machine_log(m, "[hle] CreateThread out of stack space (next %08x heap %08x size %x)\n", m->stack_next, m->heap_next, stacksize); RET(0x800200D9); }
      gsp_base = m->stack_next - stacksize;
      m->stack_next = gsp_base;
    }
    HostThread* t = machine_new_thread(m, entry, 0, 0, 0, m->prog->gp, gsp_base + stacksize - 0x80);
    if (!t) RET(0x800200D9);
    t->gstack_addr = gsp_base; t->gstack_size = stacksize;
    t->priority = prio; t->status = TH_DORMANT;
    machine_log(m, "[hle] CreateThread '%s' entry=%08x prio=%d stack=%x -> uid %x\n", name, entry, prio, stacksize, t->uid);
    RET(t->uid);
  }
  case H_sceKernelStartThread: {
    int uid = (int)A0; uint32_t arglen = A1, argp = A2;
    HostThread* t = NULL;
    for (int i = 0; i < HOST_MAX_THREADS; i++) if (m->th[i].used && m->th[i].uid == uid) { t = &m->th[i]; break; }
    if (!t) { machine_log(m, "[hle] StartThread bad uid %x\n", uid); RET(KERR_NOTFOUND); }
    uint32_t base = t->gstack_addr, top = base + t->gstack_size;
    memset(gptr(m, base), 0xFF, t->gstack_size);
    uint32_t k0 = top - 0x100;
    memset(gptr(m, k0), 0, 0x100);
    wr32(m, k0 + 0xc0, (uint32_t)t->uid);
    wr32(m, k0 + 0xc8, base);
    wr32(m, k0 + 0xf8, 0xffffffffu);
    wr32(m, k0 + 0xfc, 0xffffffffu);
    wr32(m, base, (uint32_t)t->uid);
    uint32_t sp = k0;
    if (argp && arglen > 0) {
      sp -= (arglen + 0xf) & ~0xfu;
      if (arglen < 0x10000 && argp) memcpy(gptr(m, sp), gptr(m, argp), arglen);
      t->ctx.r[4] = arglen; t->ctx.r[5] = sp;
    } else { t->ctx.r[4] = 0; t->ctx.r[5] = 0; }
    sp -= 64;
    t->ctx.r[26] = k0;
    t->ctx.r[28] = m->prog->gp;
    t->ctx.r[29] = sp; t->ctx.r[30] = sp;
    t->ctx.r[31] = NIMBUS_PSP_PC_THREAD_EXIT;
    t->ctx.pc = t->entry;
    t->ctx.budget = SLICE_BUDGET;
    t->status = TH_READY;
    machine_log(m, "[hle] StartThread %x arglen=%u argp=%08x sp=%08x k0=%08x prio=%d\n", uid, arglen, argp, sp, k0, t->priority);
    machine_yield_if_preempted(m);
    RET(0);
  }
  case H_sceKernelExitThread:
  case H_sceKernelExitDeleteThread: {
    HostThread* t = m->current;
    machine_log(m, "[hle] ExitThread %x code=%d\n", t->uid, (int)A0);
    t->exit_code = A0;
    if (t->gstack_addr) { hle_free_gstack(m, t->gstack_addr, t->gstack_size); t->gstack_addr = 0; t->gstack_size = 0; }
    t->status = TH_DEAD;
    machine_swap_to_sched(m);
    for (;;) pause();
  }
  case H_sceKernelDeleteThread: {
    for (int i = 0; i < HOST_MAX_THREADS; i++) if (m->th[i].used && m->th[i].uid == (int)A0) {
      if (m->th[i].status == TH_DORMANT) { m->th[i].status = TH_DEAD; }
      RET(0);
    }
    RET(KERR_NOTFOUND);
  }
  case H_sceKernelWaitThreadEnd:
  case H_sceKernelWaitThreadEndCB: {
    if (id == H_sceKernelWaitThreadEndCB) run_pending_callbacks(m);
    int uid = (int)A0; uint32_t tmo_ptr = A1;
    uint64_t start = m->now_us;
    uint64_t tmo = tmo_ptr ? rd32(m, tmo_ptr) : 0;
    for (;;) {
      int alive = 0;
      for (int i = 0; i < HOST_MAX_THREADS; i++) if (m->th[i].used && m->th[i].uid == uid && m->th[i].status != TH_DEAD) alive = 1;
      if (!alive) RET(0);
      if (tmo && m->now_us - start >= tmo) RET(KERR_TIMEOUT);
      block_thread(m, W_THREADEND, uid, 0, 0, tmo ? start + tmo : 0);
      if (m->stop) RET(0);
    }
  }
  case H_sceKernelDelayThread:
  case H_sceKernelDelayThreadCB: {
    if (id == H_sceKernelDelayThreadCB) run_pending_callbacks(m);
    uint32_t us = A0;
    if (us > 1000000u && m->hle_trace) machine_log(m, "[hle] long delay %u us\n", us);
    uint64_t until = m->now_us + us;
    while (m->now_us < until && !m->stop) {
      block_thread(m, W_DELAY, 0, 0, 0, until);
    }
    RET(0);
  }
  case H_sceKernelSysClock2USecWide: {
    uint64_t ticks = ((uint64_t)A1 << 32) | A0;
    if (A2) wr32(m,A2,(uint32_t)(ticks / 1000000));
    if (A3) wr32(m,A3,A2 ? ticks%1000000 : (uint32_t)ticks);
    RET(0);
  }
  case H_sceImposeSetUMDPopup: m->umd_popup = !!A0; RET(0);
  case H_sceKernelGetSystemTimeLow: RET((uint32_t)m->now_us);
  case H_sceKernelGetSystemTimeWide: RET64(m->now_us);
  case H_sceKernelSleepThread:
  case H_sceKernelSleepThreadCB: {
    if (id == H_sceKernelSleepThreadCB) run_pending_callbacks(m);
    HostThread* t = m->current;
    t->sleeps = 1;
    while (t->sleeps && !m->stop) block_thread(m, W_SLEEP, 0, 0, 0, 0);
    RET(0);
  }
  case H_sceKernelWakeupThread: {
    for (int i = 0; i < HOST_MAX_THREADS; i++) if (m->th[i].used && m->th[i].uid == (int)A0) {
      if (m->th[i].status == TH_BLOCKED && m->th[i].wait_kind == W_SLEEP) { m->th[i].sleeps = 0; m->th[i].status = TH_READY; machine_yield_if_preempted(m); }
      RET(0);
    }
    RET(KERR_NOTFOUND);
  }
  case H_sceKernelChangeThreadPriority: {
    for (int i = 0; i < HOST_MAX_THREADS; i++) if (m->th[i].used && m->th[i].uid == (int)A0) { m->th[i].priority = (int)A1; RET(0); }
    RET(0);
  }
  case H_sceKernelChangeCurrentThreadAttr: RET(0);
  case H_sceKernelGetThreadCurrentPriority: RET(m->current ? m->current->priority : 0x20);
  /* semaphores */
  case H_sceKernelCreateSema: {
    char name[32]; gstr(m, A0, name, sizeof name);
    int slot = -1;
    for (int i = 0; i < HOST_MAX_SEMA; i++) if (!m->sema[i].used) { slot = i; break; }
    if (slot < 0) RET(0x800200D9);
    HostSema* s = &m->sema[slot];
    s->used = 1; s->uid = m->next_obj_uid++; s->count = (int)A2; s->init = (int)A2; s->attr = A1; s->max = (int)A3; strncpy(s->name, name, 31);
    machine_log(m, "[hle] CreateSema '%s' init=%d max=%d -> %x\n", name, s->count, s->max, s->uid);
    RET(s->uid);
  }
  case H_sceKernelDeleteSema: {
    for (int i = 0; i < HOST_MAX_SEMA; i++) if (m->sema[i].used && m->sema[i].uid == (int)A0) { m->sema[i].used = 0; RET(0); }
    RET(KERR_NOTFOUND);
  }
  case H_sceKernelSignalSema: {
    for (int i = 0; i < HOST_MAX_SEMA; i++) if (m->sema[i].used && m->sema[i].uid == (int)A0) {
      HostSema* s = &m->sema[i];
      int n = (int)A1;
      if (n <= 0) RET(KERR_ILLEGAL);
      if ((int64_t)s->count + n > s->max) RET(0x800201bcu);   /* SCE_KERNEL_ERROR_SEMA_OVF */
      s->count += n;
      sema_handoff(m, s);
      machine_yield_if_preempted(m);
      RET(0);
    }
    RET(KERR_NOTFOUND);
  }
  case H_sceKernelWaitSema:
  case H_sceKernelWaitSemaCB: {
    if (id == H_sceKernelWaitSemaCB) run_pending_callbacks(m);
    int uid = (int)A0; int need = (int)A1; uint32_t tmo_ptr = A2;
    uint64_t tmo = tmo_ptr ? rd32(m, tmo_ptr) : 0;
    uint64_t start = m->now_us;
    HostSema* s = NULL;
    for (int i = 0; i < HOST_MAX_SEMA; i++) if (m->sema[i].used && m->sema[i].uid == uid) { s = &m->sema[i]; break; }
    if (!s) RET(KERR_NOTFOUND);
    if (need <= 0 || need > s->max) RET(KERR_ILLEGAL);
    if (s->count >= need && !sema_has_waiters(m, uid)) { s->count -= need; RET(0); }
    m->current->sema_granted = 0;
    m->current->wait_seq = ++g_sema_seq;
    block_thread(m, W_SEMA, uid, (uint32_t)need, 0, tmo ? start + tmo : 0);
    if (m->stop) RET(0);
    if (m->current->sema_granted) { m->current->sema_granted = 0; RET(0); }
    RET(KERR_TIMEOUT);
  }
  case H_sceKernelPollSema: {
    int need = (int)A1;
    for (int i = 0; i < HOST_MAX_SEMA; i++) if (m->sema[i].used && m->sema[i].uid == (int)A0) {
      if (need <= 0 || need > m->sema[i].max) RET(KERR_ILLEGAL);
      if (m->sema[i].count >= need && !sema_has_waiters(m, (int)A0)) { m->sema[i].count -= need; RET(0); }
      RET(KERR_SEMA_ZERO);
    }
    RET(KERR_NOTFOUND);
  }
  case H_sceKernelReferSemaStatus: {
    uint32_t out = A1;
    if (!out) RET(KERR_ILLEGAL);
    for (int i = 0; i < HOST_MAX_SEMA; i++) if (m->sema[i].used && m->sema[i].uid == (int)A0) {
      memset(gptr(m, out), 0, 56);
      wr32(m, out, 56);
      strncpy((char*)gptr(m, out + 4), m->sema[i].name, 31);
      wr32(m, out + 36, (uint32_t)m->sema[i].attr);
      wr32(m, out + 40, (uint32_t)m->sema[i].init);
      wr32(m, out + 44, (uint32_t)m->sema[i].count);
      wr32(m, out + 48, (uint32_t)m->sema[i].max);
      { int nw = 0; for (int k = 0; k < HOST_MAX_THREADS; k++) if (m->th[k].used && m->th[k].status == TH_BLOCKED && m->th[k].wait_kind == W_SEMA && m->th[k].wait_obj == (int)A0) nw++; wr32(m, out + 52, (uint32_t)nw); }
      RET(0);
    }
    RET(KERR_NOTFOUND);
  }
  /* event flags */
  case H_sceKernelCreateEventFlag: {
    char name[32]; gstr(m, A0, name, sizeof name);
    int slot = -1;
    for (int i = 0; i < HOST_MAX_EVF; i++) if (!m->evf[i].used) { slot = i; break; }
    if (slot < 0) RET(0x800200D9);
    HostEvf* e = &m->evf[slot];
    e->used = 1; e->uid = m->next_obj_uid++; e->bits = A2; strncpy(e->name, name, 31);
    RET(e->uid);
  }
  case H_sceKernelDeleteEventFlag: {
    for (int i = 0; i < HOST_MAX_EVF; i++) if (m->evf[i].used && m->evf[i].uid == (int)A0) { m->evf[i].used = 0; RET(0); }
    RET(KERR_NOTFOUND);
  }
  case H_sceKernelSetEventFlag: {
    for (int i = 0; i < HOST_MAX_EVF; i++) if (m->evf[i].used && m->evf[i].uid == (int)A0) { m->evf[i].bits |= A1; machine_yield_if_preempted(m); RET(0); }
    RET(KERR_NOTFOUND);
  }
  case H_sceKernelClearEventFlag: {
    for (int i = 0; i < HOST_MAX_EVF; i++) if (m->evf[i].used && m->evf[i].uid == (int)A0) { m->evf[i].bits &= ~A1; RET(0); }
    RET(KERR_NOTFOUND);
  }
  case H_sceKernelPollEventFlag: {
    int uid = (int)A0; uint32_t bits = A1; int mode = (int)A2; uint32_t outbits = A3;
    HostEvf* e = NULL;
    for (int i = 0; i < HOST_MAX_EVF; i++) if (m->evf[i].used && m->evf[i].uid == uid) { e = &m->evf[i]; break; }
    if (!e) RET(KERR_NOTFOUND);
    uint32_t f = e->bits;
    int ok = (mode & 1) ? ((f & bits) != 0) : ((f & bits) == bits);
    if (!ok) RET(KERR_TIMEOUT);
    uint32_t matched = f & bits;
    if (outbits) wr32(m, outbits, matched);
    if (mode & 0x20) e->bits &= ~matched;
    RET(0);
  }
  case H_sceKernelWaitEventFlag:
  case H_sceKernelWaitEventFlagCB: {
    if (id == H_sceKernelWaitEventFlagCB) run_pending_callbacks(m);
    int uid = (int)A0; uint32_t bits = A1; int mode = (int)A2; uint32_t outbits = A3; uint32_t tmo_ptr = T0;
    uint64_t tmo = tmo_ptr ? rd32(m, tmo_ptr) : 0;
    uint64_t start = m->now_us;
    HostEvf* e = NULL;
    for (int i = 0; i < HOST_MAX_EVF; i++) if (m->evf[i].used && m->evf[i].uid == uid) { e = &m->evf[i]; break; }
    if (!e) RET(KERR_NOTFOUND);
    for (;;) {
      uint32_t f = e->bits;
      int ok = (mode & 1) ? ((f & bits) != 0) : ((f & bits) == bits);
      if (ok) {
        uint32_t matched = f & bits;
        if (outbits) wr32(m, outbits, matched);
        if (mode & 0x20) e->bits &= ~matched;
        RET(0);
      }
      if (tmo && m->now_us - start >= tmo) RET(KERR_TIMEOUT);
      block_thread(m, W_EVF, uid, bits, mode, tmo ? start + tmo : 0);
      if (m->stop) RET(0);
    }
  }
  /* mailbox */
  case H_sceKernelCreateMbx: {
    int slot = -1;
    for (int i = 0; i < HOST_MAX_MBX; i++) if (!m->mbx[i].used) { slot = i; break; }
    if (slot < 0) RET(0x800200D9);
    HostMbx* b = &m->mbx[slot];
    memset(b, 0, sizeof *b); b->used = 1; b->uid = m->next_obj_uid++;
    RET(b->uid);
  }
  case H_sceKernelDeleteMbx: {
    for (int i = 0; i < HOST_MAX_MBX; i++) if (m->mbx[i].used && m->mbx[i].uid == (int)A0) { m->mbx[i].used = 0; RET(0); }
    RET(KERR_NOTFOUND);
  }
  case H_sceKernelSendMbx: {
    for (int i = 0; i < HOST_MAX_MBX; i++) if (m->mbx[i].used && m->mbx[i].uid == (int)A0) {
      HostMbx* b = &m->mbx[i];
      if (b->count >= 32) RET(0x800201AE);
      if (!A1) RET(KERR_ILLEGAL);
      b->msgs[b->tail] = A1;
      b->tail = (b->tail + 1) % 32; b->count++;
      machine_yield_if_preempted(m);
      RET(0);
    }
    RET(KERR_NOTFOUND);
  }
  case H_sceKernelReceiveMbx:
  case H_sceKernelReceiveMbxCB:
  case H_sceKernelPollMbx: {
    for (int i = 0; i < HOST_MAX_MBX; i++) if (m->mbx[i].used && m->mbx[i].uid == (int)A0) {
      HostMbx* b = &m->mbx[i];
      if (!A1) RET(KERR_ILLEGAL);
      uint32_t timeout = id == H_sceKernelPollMbx ? 0 : A2;
      uint64_t end = timeout ? m->now_us+rd32(m,timeout) : 0;
      while (!b->count) {
        if (id == H_sceKernelPollMbx) RET(KERR_MBX_NOMSG);
        if (timeout && end<=m->now_us) { wr32(m,timeout,0); RET(KERR_TIMEOUT); }
        if (id == H_sceKernelReceiveMbxCB) run_pending_callbacks(m);
        if (!b->count) block_thread(m,W_MBX,b->uid,0,0,end);
        if (m->stop || !b->used || b->uid!=(int)A0) RET(KERR_NOTFOUND);
      }
      if (timeout) wr32(m,timeout,end>m->now_us ? (uint32_t)(end-m->now_us):0);
      wr32(m,A1,b->msgs[b->head]);
      b->head = (b->head + 1) % 32; b->count--;
      RET(0);
    }
    RET(KERR_NOTFOUND);
  }
  /* callbacks */
  case H_sceKernelCreateCallback: {
    char name[32]; gstr(m, A0, name, sizeof name);
    int slot = -1;
    for (int i = 0; i < HOST_MAX_CB; i++) if (!m->cb[i].used) { slot = i; break; }
    if (slot < 0) RET(0x800200D9);
    HostCb* b = &m->cb[slot];
    b->used = 1; b->uid = m->next_obj_uid++; b->entry = A1; b->common = A2; strncpy(b->name, name, 31);
    machine_log(m, "[hle] CreateCallback '%s' func=%08x common=%08x -> %x\n", name, A1, A2, b->uid);
    RET(b->uid);
  }
  /* lw mutex (workarea: +0 lockLevel, +4 owner uid, +8 attr, +12 numWait, +16 uid) */
  case H_sceKernelCreateLwMutex: {
    uint32_t wa = A0; int init = (int)A3;
    char name[32]; gstr(m, A1, name, sizeof name);
    int slot = -1;
    for (int i = 0; i < HOST_MAX_LWM; i++) if (!m->lwm[i].used) { slot = i; break; }
    if (slot < 0) RET(0x800200D9);
    HostLwM* l = &m->lwm[slot];
    memset(l, 0, sizeof *l);
    l->used = 1; l->workarea = wa; l->attr = (int)A2; l->uid = m->next_obj_uid++;
    l->owner = init > 0 && m->current ? m->current->uid : 0;
    l->level = init; l->lock = init > 0 ? 1 : 0;
    strncpy(l->name, name, 31);
    if (wa) {
      wr32(m, wa + 0, (uint32_t)l->level);
      wr32(m, wa + 4, (uint32_t)l->owner);
      wr32(m, wa + 8, (uint32_t)l->attr);
      wr32(m, wa + 12, 0);
      wr32(m, wa + 16, (uint32_t)l->uid);
    }
    { static int lg = 0; if (lg++ < 16) machine_log(m, "[hle] CreateLwMutex '%s' wa=%08x attr=%x init=%d -> %x\n", name, wa, A2, init, l->uid); }
    RET(0);
  }
  case H_sceKernelDeleteLwMutex: {
    for (int i = 0; i < HOST_MAX_LWM; i++) if (m->lwm[i].used && m->lwm[i].workarea == A0) {
      int uid = m->lwm[i].uid;
      for (int k = 0; k < HOST_MAX_THREADS; k++) if (m->th[k].used && m->th[k].status == TH_BLOCKED && m->th[k].wait_kind == W_LWMUTEX && m->th[k].wait_obj == uid) { m->th[k].status = TH_READY; m->th[k].wait_kind = W_NONE; }
      m->lwm[i].used = 0;
      if (A0) { wr32(m, A0 + 12, 0); wr32(m, A0 + 16, 0xffffffffu); }
      RET(0);
    }
    RET(0x800201CA);
  }
  case H_sceKernelLockLwMutexCB:
  case H_sceKernelLockLwMutex: {
    if (id==H_sceKernelLockLwMutexCB) run_pending_callbacks(m);
    uint32_t wa = A0; int count = (int)A1; if (count <= 0) count = 1;
    HostLwM* l = NULL;
    for (int i = 0; i < HOST_MAX_LWM; i++) if (m->lwm[i].used && m->lwm[i].workarea == wa) { l = &m->lwm[i]; break; }
    if (!l) {
      // fall back to uid stored in the workarea if the game passed a different pointer
      if (wa) {
        uint32_t uid = rd32(m, wa + 16);
        for (int i = 0; i < HOST_MAX_LWM; i++) if (m->lwm[i].used && m->lwm[i].uid == (int)uid) { l = &m->lwm[i]; break; }
      }
    }
    if (!l) { machine_log(m, "[hle] LockLwMutex wa=%08x unknown\n", wa); RET(0); }
    int self = m->current ? m->current->uid : 0;
    for (;;) {
      if (l->owner == 0) {
        l->owner = self; l->level = count; l->lock = 1;
        if (wa) { wr32(m, wa + 0, (uint32_t)l->level); wr32(m, wa + 4, (uint32_t)l->owner); }
        RET(0);
      }
      if (l->owner == self) {
        if (!(l->attr & 0x200)) { machine_log(m, "[hle] LockLwMutex wa=%08x recursive not allowed\n", wa); RET(0x800201CF); }
        l->level += count;
        if (wa) wr32(m, wa + 0, (uint32_t)l->level);
        RET(0);
      }
      block_thread(m, W_LWMUTEX, l->uid, 0, 0, 0);
      if (m->stop) RET(0);
    }
  }
  case H_sceKernelUnlockLwMutex: {
    uint32_t wa = A0; int count = (int)A1; if (count <= 0) count = 1;
    HostLwM* l = NULL;
    for (int i = 0; i < HOST_MAX_LWM; i++) if (m->lwm[i].used && m->lwm[i].workarea == wa) { l = &m->lwm[i]; break; }
    if (!l && wa) {
      uint32_t uid = rd32(m, wa + 16);
      for (int i = 0; i < HOST_MAX_LWM; i++) if (m->lwm[i].used && m->lwm[i].uid == (int)uid) { l = &m->lwm[i]; break; }
    }
    if (!l) RET(0);
    int self = m->current ? m->current->uid : 0;
    if (l->owner != self) { machine_log(m, "[hle] UnlockLwMutex wa=%08x not owner (owner %x self %x)\n", wa, l->owner, self); RET(0x800201CC); }
    l->level -= count;
    if (l->level > 0) {
      if (wa) wr32(m, wa + 0, (uint32_t)l->level);
      RET(0);
    }
    l->level = 0; l->owner = 0; l->lock = 0;
    if (wa) { wr32(m, wa + 0, 0); wr32(m, wa + 4, 0); }
    machine_yield_if_preempted(m);
    RET(0);
  }


  /* full mutexes (ThreadManForUser) + remaining thread ops used by the earlier port */
  case H_sceKernelCreateFpl: {
    int slot = -1;
    for (int i = 0; i < 32; i++) if (!h_fpl[i].used) { slot = i; break; }
    if (slot < 0) RET(0x800200D9);
    uint32_t block = (A3 + 0x3fu) & ~0x3fu; if (block < 64) block = 64;
    uint32_t blocks = T0 > 0 && T0 < 4096 ? T0 : 64;
    uint32_t total = block * blocks;
    uint32_t uid = machine_alloc_block(m, 0, total, 0);
    if (!uid) RET(0x800200D9);
    uint32_t base = 0;
    for (int i = 0; i < HOST_MAX_MEM; i++) if (m->memblocks[i].used && m->memblocks[i].uid == (int)uid) { base = m->memblocks[i].addr; break; }
    h_fpl[slot].used = 1; h_fpl[slot].uid = m->next_obj_uid++; h_fpl[slot].base = base; h_fpl[slot].next = 0; h_fpl[slot].block = block; h_fpl[slot].blocks = blocks;
    { static int lg = 0; if (lg++ < 8) machine_log(m, "[hle] CreateFpl args=%08x,%08x,%08x,%08x,%08x blocks=%u block=%u base=%08x -> %x\n", A0,A1,A2,A3,T0, blocks, block, base, h_fpl[slot].uid); }
    RET(h_fpl[slot].uid);
  }
  case H_sceKernelDeleteFpl: {
    for (int i = 0; i < 32; i++) if (h_fpl[i].used && h_fpl[i].uid == (int)A0) { h_fpl[i].used = 0; RET(0); }
    RET(KERR_NOTFOUND);
  }
  case H_sceKernelTryAllocateFpl: {
    for (int i = 0; i < 32; i++) if (h_fpl[i].used && h_fpl[i].uid == (int)A0) {
      if (h_fpl[i].next >= h_fpl[i].blocks) RET(0x800201BC);
      uint32_t addr = h_fpl[i].base + h_fpl[i].next * h_fpl[i].block;
      h_fpl[i].next++;
      if (A1) wr32(m, A1, addr);
      RET(0);
    }
    RET(KERR_NOTFOUND);
  }
  case H_sceKernelCreateMutex: {
    char name[64]; gstr(m, A0, name, sizeof name);
    int slot = -1;
    for (int i = 0; i < HOST_MAX_MUTEX; i++) if (!m->mutex[i].used) { slot = i; break; }
    if (slot < 0) RET(0x800200D9);
    HostMutex* x = &m->mutex[slot];
    memset(x, 0, sizeof *x);
    x->used = 1; x->uid = m->next_obj_uid++; x->attr = (int)A1;
    x->init = (int)A2; x->level = (int)A2;
    x->owner = (A2 > 0 && m->current) ? m->current->uid : 0;
    strncpy(x->name, name, 31);
    { static int lg = 0; if (lg++ < 24) machine_log(m, "[hle] CreateMutex '%s' attr=%x init=%d -> %x\n", name, A1, (int)A2, x->uid); }
    RET(x->uid);
  }
  case H_sceKernelDeleteMutex: {
    for (int i = 0; i < HOST_MAX_MUTEX; i++) if (m->mutex[i].used && m->mutex[i].uid == (int)A0) {
      int uid = m->mutex[i].uid;
      for (int k = 0; k < HOST_MAX_THREADS; k++) if (m->th[k].used && m->th[k].status == TH_BLOCKED && m->th[k].wait_kind == W_LWMUTEX && m->th[k].wait_obj == uid) { m->th[k].status = TH_READY; m->th[k].wait_kind = W_NONE; }
      m->mutex[i].used = 0; RET(0);
    }
    RET(KERR_NOTFOUND);
  }
  case H_sceKernelLockMutexCB:
  case H_sceKernelTryLockMutex: {
    int cb = (id == H_sceKernelLockMutexCB);
    if (cb) run_pending_callbacks(m);
    int uid = (int)A0; int count = (int)A1; if (count <= 0) count = 1;
    HostMutex* x = NULL;
    for (int i = 0; i < HOST_MAX_MUTEX; i++) if (m->mutex[i].used && m->mutex[i].uid == uid) { x = &m->mutex[i]; break; }
    if (!x) RET(KERR_NOTFOUND);
    int self = m->current ? m->current->uid : 0;
    for (;;) {
      if (x->owner == 0) { x->owner = self; x->level = count; RET(0); }
      if (x->owner == self) {
        if (!(x->attr & 0x200)) RET(0x800201CF);
        x->level += count; RET(0);
      }
      if (!cb) RET(0x800201C8); /* try-lock failed */
      block_thread(m, W_LWMUTEX, uid, 0, 0, 0);
      if (m->stop) RET(0);
    }
  }
  case H_sceKernelUnlockMutex: {
    int uid = (int)A0; int count = (int)A1; if (count <= 0) count = 1;
    HostMutex* x = NULL;
    for (int i = 0; i < HOST_MAX_MUTEX; i++) if (m->mutex[i].used && m->mutex[i].uid == uid) { x = &m->mutex[i]; break; }
    if (!x) RET(KERR_NOTFOUND);
    int self = m->current ? m->current->uid : 0;
    if (x->owner != self) RET(0x800201CC);
    x->level -= count;
    if (x->level <= 0) { x->level = 0; x->owner = 0; machine_yield_if_preempted(m); }
    RET(0);
  }
  case H_sceKernelDeleteCallback: {
    for (int i = 0; i < HOST_MAX_CB; i++) if (m->cb[i].used && m->cb[i].uid == (int)A0) { m->cb[i].used = 0; RET(0); }
    RET(KERR_NOTFOUND);
  }
  case H_sceKernelCheckCallback: RET(0);
  case H_sceKernelGetThreadExitStatus: {
    if (A1) wr32(m, A1, 0);
    for (int i = 0; i < HOST_MAX_THREADS; i++) if (m->th[i].used && m->th[i].uid == (int)A0) RET(0);
    RET(KERR_NOTFOUND);
  }
  case H_sceKernelSuspendThread: RET(0);
  case H_sceKernelResumeThread: {
    for (int i = 0; i < HOST_MAX_THREADS; i++) if (m->th[i].used && m->th[i].uid == (int)A0) {
      if (m->th[i].status == TH_BLOCKED && m->th[i].wait_kind == W_SLEEP) { m->th[i].sleeps = 0; m->th[i].status = TH_READY; }
      RET(0);
    }
    RET(KERR_NOTFOUND);
  }
  case H_sceKernelTerminateThread: {
    for (int i = 0; i < HOST_MAX_THREADS; i++) if (m->th[i].used && m->th[i].uid == (int)A0) {
      machine_log(m, "[hle] TerminateThread %x (self=%d)\n", (int)A0, m->current && m->th[i].uid == m->current->uid);
      if (!(m->current && m->th[i].uid == m->current->uid)) { m->th[i].status = TH_DEAD; m->th[i].exit_code = A1; }
      RET(0);
    }
    RET(KERR_NOTFOUND);
  }

  case H_sceKernelTerminateDeleteThread: {
    for (int i = 0; i < HOST_MAX_THREADS; i++) if (m->th[i].used && m->th[i].uid == (int)A0) {
      if (!(m->current && m->th[i].uid == m->current->uid)) { m->th[i].status = TH_DEAD; m->th[i].exit_code = 0; }
      RET(0);
    }
    RET(KERR_NOTFOUND);
  }
  case H_sceKernelReferThreadStatus: {
    uint32_t out = A1; if (!out) RET(KERR_ILLEGAL);
    for (int i = 0; i < HOST_MAX_THREADS; i++) if (m->th[i].used && m->th[i].uid == (int)(A0 ? A0 : (uint32_t)(m->current ? m->current->uid : 0))) {
      HostThread* t = &m->th[i];
      memset(gptr(m, out), 0, 104); wr32(m, out, 104); strcpy((char*)gptr(m, out + 4), "thread");
      wr32(m, out + 40, t->status == TH_READY ? 1u : t->status == TH_BLOCKED ? 4u : 0x10u);   /* RUNNING-ish / WAITING / DEAD */
      wr32(m, out + 44, t->entry); wr32(m, out + 52, (uint32_t)t->gstack_size);
      wr32(m, out + 60, (uint32_t)t->priority); wr32(m, out + 64, (uint32_t)t->priority);
      wr32(m, out + 84, t->exit_code);
      RET(0);
    }
    RET(KERR_NOTFOUND);
  }
  case H_sceUmdGetDiscInfo: { if (A0) { wr32(m, A0, 8); wr32(m, A0 + 4, 0x10); } RET(0); }

  /* ======================= Kernel_Library ======================= */
  case H_sceKernelCpuSuspendIntr: RET(1);
  case H_sceKernelCpuResumeIntr: RET(0);
  case H_sceKernelGetThreadId: RET(m->current ? m->current->uid : 0);
  case H_sceKernelMemset: {
    uint32_t dst = A0, val = A1, n = A2;
    if (n && n < 0x08000000u) memset(gptr(m, dst), (int)(val & 0xff), n);
    RET(dst);
  }
  case H_sceKernelSetCompiledSdkVersion: RET(0);
  case H_sceKernelMemcpy: {
    uint32_t dst = A0, src = A1, n = A2;
    if (n && n < 0x08000000u) memmove(gptr(m, dst), gptr(m, src), n);
    RET(dst);
  }

  /* ======================= SysMemUserForUser ======================= */
  case H_sceKernelAllocPartitionMemory: {
    uint32_t uid = machine_alloc_block(m, (int)A2, A3, T0);
    RET(uid);
  }
  case H_sceKernelFreePartitionMemory: {
    for (int i = 0; i < HOST_MAX_MEM; i++) if (m->memblocks[i].used && m->memblocks[i].uid == (int)A0) { m->memblocks[i].used = 0; RET(0); }
    RET(0);
  }
  case H_sceKernelGetBlockHeadAddr: {
    for (int i = 0; i < HOST_MAX_MEM; i++) if (m->memblocks[i].used && m->memblocks[i].uid == (int)A0) RET(m->memblocks[i].addr);
    RET(0);
  }
  case H_sceKernelPrintf: {
    char fmt[256]; gstr(m, A0, fmt, sizeof fmt);
    machine_log(m, "[guest printf] %s\n", fmt);
    RET(0);
  }
  case H_sceKernelSetCompilerVersion:
  case H_SysMemUserForUser_nid_1b4217bc: RET(0);

  /* ======================= ModuleMgr ======================= */
  case H_sceKernelLoadModule: {
    char p[256]; gstr(m, A0, p, sizeof p);
    machine_log(m, "[hle] LoadModule '%s' flags=%x\n", p, A1);
    static int modseq = 0x300;
    RET(++modseq);
  }
  case H_ModuleMgrForUser_nid_8f2df740:
  case H_sceKernelGetModuleId:
  case H_sceKernelStartModule:
  case H_sceKernelStopModule:
  case H_sceKernelUnloadModule: {
    if (id == H_sceKernelStartModule && A3) wr32(m, A3, 0);
    RET(0);
  }
  case H_sceKernelGetModuleIdByAddress: RET(0);

  /* ======================= LoadExec / Stdio ======================= */
  case H_sceKernelExitGame: machine_log(m, "[hle] sceKernelExitGame\n"); machine_stop(m, 0); RET(0);
  case H_sceKernelRegisterExitCallback: RET(0);
  case H_sceKernelStdin: RET(0);
  case H_sceKernelStdout: RET(1);
  case H_sceKernelStderr: RET(2);

  /* ======================= IoFileMgrForUser ======================= */
  case H_sceIoOpen: {
    char p[512]; gstr(m, A0, p, sizeof p);
    int32_t fd = io_open_p(m, p, A1, A2);
    machine_log(m, "[io] open '%s' flags=%x -> %d\n", p, A1, fd);
    RET(fd);
  }
  case H_sceIoClose: {
    int32_t r = hashi_psp_io_close(m->io, (int)A0);
    RET(r);
  }
  case H_sceIoRead: {
    uint32_t fd = A0, buf = A1, n = A2;
    if (n > 0x04000000u) RET(0x80010016);
    int kind = hashi_psp_io_fd_kind(m->io, (int)fd);
    int64_t r = hashi_psp_io_read(m->io, (int)fd, gptr(m, buf), n, NULL);
    { static int rdlog2 = 0; if (rdlog2++ < 12) machine_log(m, "[io] read fd=%u kind=%d buf=%08x n=%u -> %lld\n", fd, kind, buf, n, (long long)r); }
    RET(r);
  }
  case H_sceIoWrite: {
    uint32_t fd = A0, buf = A1, n = A2;
    int64_t r = hashi_psp_io_write(m->io, (int)fd, gptr(m, buf), n, NULL);
    RET(r);
  }
  case H_sceIoLseek: {
    int64_t off = (int64_t)((uint64_t)A2 | ((uint64_t)A3 << 32));
    int64_t r = hashi_psp_io_lseek(m->io, (int)A0, off, (int)T0);
    machine_log(m, "[io] lseek ra=%08x args=%08x,%08x,%08x,%08x kind=%d off=%lld whence=%u -> %lld\n", c->r[31], A0, A1, A2, A3, hashi_psp_io_fd_kind(m->io, (int)A0), (long long)off, T0, (long long)r);
    RET64(r);
  }
  case H_sceIoGetstat: {
    char p[512]; gstr(m, A0, p, sizeof p); norm_path(p);
    uint8_t st[128]; memset(st, 0, sizeof st);
    int32_t r = hashi_psp_io_getstat(m->io, p, st);
    if (r < 0) {
      char up[512]; strncpy(up, p, sizeof up - 1); up[sizeof up - 1] = 0; for (char* s = up; *s; s++) if (*s >= 'a' && *s <= 'z') *s -= 32;
      r = hashi_psp_io_getstat(m->io, up, st);
    }
    if (r == 0 && A1) memcpy(gptr(m, A1), st, 88);
    RET(r);
  }
  case H_sceIoRename: {
    char po[512], pn[512]; gstr(m, A0, po, sizeof po); gstr(m, A1, pn, sizeof pn); norm_path(po); norm_path(pn);
    int32_t r = hashi_psp_io_rename(m->io, po, pn);
    machine_log(m, "[io] rename '%s' -> '%s' = %d\n", po, pn, r);
    RET(r);
  }
  case H_sceIoMkdir: {
    char p[512]; gstr(m, A0, p, sizeof p); norm_path(p);
    int32_t r = hashi_psp_io_mkdir(m->io, p);
    machine_log(m, "[io] mkdir '%s' mode=%x -> %d\n", p, A1, r);
    RET(r);
  }
  case H_sceIoDopen: {
    char p[512]; gstr(m, A0, p, sizeof p); norm_path(p);
    int32_t fd = hashi_psp_io_dopen(m->io, p);
    if (fd < 0) { char up[512]; strncpy(up, p, sizeof up - 1); up[sizeof up - 1] = 0; for (char* s = up; *s; s++) if (*s >= 'a' && *s <= 'z') *s -= 32; fd = hashi_psp_io_dopen(m->io, up); }
    machine_log(m, "[io] dopen '%s' -> %d\n", p, fd);
    RET(fd);
  }
  case H_sceIoDread: {
    if (!A1) RET(0x80010016);
    memset(gptr(m, A1), 0, 352);
    int32_t r = hashi_psp_io_dread(m->io, (int)A0, gptr(m, A1));
    RET(r);
  }
  case H_sceIoDclose: RET(hashi_psp_io_close(m->io, (int)A0));
  case H_sceIoChangeAsyncPriority: RET(0);
  case H_sceIoDevctl: {
    /* (device, cmd, indata, inlen, outdata, outlen). Memory stick commands answer from the host store; unknown commands are logged. */
    uint32_t cmd = A1, in = A2, out = T0;
    char dev[32]; gstr(m, A0, dev, sizeof dev);
    machine_log(m, "[io] devctl '%s' cmd=%08x in=%08x inlen=%u out=%08x outlen=%u\n", dev, cmd, in, A3, out, c->r[9]);
    if (cmd == 0x02425823u) { if (ram_span(out, 4)) wr32(m, out, 1); RET(0); }              /* is a memory stick inserted: yes */
    if (cmd == 0x02415821u) RET(0);                                                          /* register the insert / eject callback */
    if (cmd == 0x02425818u) {                                                                /* free space of the stick */
      uint32_t st = ram_span(in, 4) ? rd32(m, in) : 0;
      struct statvfs fs; uint64_t freeb = 0;
      if (!statvfs(m->memstick_root, &fs)) freeb = (uint64_t)fs.f_bavail * fs.f_frsize;
      if (freeb > (64ull << 20)) freeb = 64ull << 20;
      uint32_t sector = 0x200, per = 0x40, clusters = (uint32_t)((64ull << 20) / (sector * per)), freec = (uint32_t)(freeb / (sector * per));
      if (ram_span(st, 20)) { wr32(m, st, clusters); wr32(m, st + 4, freec); wr32(m, st + 8, clusters); wr32(m, st + 12, sector); wr32(m, st + 16, per); }
      RET(0);
    }
    RET(0);
  }
  case H_sceIoOpenAsync: {
    char p[512]; gstr(m, A0, p, sizeof p);
    int32_t fd = io_open_p(m, p, A1, A2);
    machine_log(m, "[io] open-async '%s' -> %d\n", p, fd);
    if (fd >= 0 && fd < 128) { async_done[fd] = 1; async_cmd[fd] = 1; async_res[fd] = fd; }
    RET(fd);
  }
  case H_sceIoReadAsync: {
    uint32_t fd = A0, buf = A1, n = A2;
    int64_t r;
    r = hashi_psp_io_read(m->io, (int)fd, gptr(m, buf), n, NULL);
    { static int rdlog3 = 0; if (rdlog3++ < 60) machine_log(m, "[io] read-async fd=%u buf=%08x n=%u -> %lld\n", fd, buf, n, (long long)r); }
    if (fd < 128) { async_done[fd] = 1; async_cmd[fd] = 3; async_res[fd] = r; }
    RET(0);
  }
  case H_sceIoLseekAsync: {
    uint32_t fd = A0;
    int64_t off = (int64_t)((uint64_t)A2 | ((uint64_t)A3 << 32));
    int64_t r = hashi_psp_io_lseek(m->io, (int)fd, off, (int)T0);
    if (m->hle_trace) machine_log(m, "[io] lseek-async fd=%u off=%lld whence=%u -> %lld\n", fd, (long long)off, T0, (long long)r);
    if (fd < 128) { async_done[fd] = 1; async_cmd[fd] = 5; async_res[fd] = r; }
    RET(0);
  }
  case H_sceIoCloseAsync: {
    uint32_t fd = A0;
    int32_t r;
    r = hashi_psp_io_close(m->io, (int)fd);
    if (fd < 128) { async_done[fd] = 1; async_cmd[fd] = 2; async_res[fd] = r; }
    RET(0);
  }
  case H_sceIoIoctlAsync: {
    uint32_t fd = A0; uint32_t cmd = A1;
    int64_t res = 0;
    machine_log(m, "[io] ioctl-async ra=%08x fd=%u cmd=%08x a2=%08x a3=%08x\n", c->r[31], fd, cmd, A2, A3);
    if (cmd == 0x04100001u) {
      // PGD DRM check: only PGD magic disc files pass; everything else returns EINVAL.
      res = 0x80010016;
      const char* p = hashi_psp_io_fd_path(m->io, (int)fd);
      HashiPspDiscEntry de;
      if (p && hashi_psp_disc_resolve(m->disc, p, &de) == 0 && !de.is_dir) {
        uint8_t head[16]; int ok = 0;
        if (m->disc->read(m->disc->user, (uint64_t)de.lbn * 2048, head, 16) && head[0] == 0 && head[1] == 'P' && head[2] == 'G' && head[3] == 'D') ok = 1;
        if (ok) res = 0;
      }
      if (m->hle_trace) machine_log(m, "[io] ioctl 0x04100001 fd=%u -> %llx\n", fd, (unsigned long long)res);
    }
    if (fd < 128) { async_done[fd] = 1; async_cmd[fd] = 6; async_res[fd] = res; }
    RET(0);
  }
  case H_sceIoWaitAsync:
  case H_sceIoWaitAsyncCB: {
    if (id == H_sceIoWaitAsyncCB) run_pending_callbacks(m);
    uint32_t fd = A0, resptr = A1;
    if (fd < 128 && async_done[fd]) {
      if (resptr) { uint64_t v = (uint64_t)async_res[fd]; wr32(m, resptr, (uint32_t)v); wr32(m, resptr + 4, (uint32_t)(v >> 32)); }
      async_done[fd] = 0;
    }
    RET(0);
  }
  case H_sceIoPollAsync: {
    uint32_t fd = A0, resptr = A1;
    if (fd < 128 && async_done[fd]) {
      if (resptr) { uint64_t v = (uint64_t)async_res[fd]; wr32(m, resptr, (uint32_t)v); wr32(m, resptr + 4, (uint32_t)(v >> 32)); }
      async_done[fd] = 0;
      RET(1);
    }
    RET(1);
  }

  /* ======================= UtilsForUser ======================= */
  case H_sceKernelLibcGettimeofday: {
    uint32_t tv = A0;
    if (tv) { wr32(m, tv, (uint32_t)(m->now_us / 1000000u)); wr32(m, tv + 4, (uint32_t)(m->now_us % 1000000u)); }
    if (A1) { wr32(m, A1, 0); wr32(m, A1 + 4, 0); }
    RET(0);
  }
  case H_sceKernelLibcClock: RET((uint32_t)(m->now_us / 1000u));
  case H_sceKernelLibcTime: {
    uint32_t now = 1797465600u + (uint32_t)(m->now_us / 1000000u);
    if (A0) wr32(m, A0, now);
    RET(now);
  }
  case H_sceKernelDcacheWritebackAll:
  case H_sceKernelDcacheWritebackInvalidateAll:
  case H_sceKernelDcacheInvalidateRange:
  case H_sceKernelDcacheWritebackRange: RET(0);

  /* ======================= sceSuspendForUser ======================= */
  case H_sceKernelPowerTick:
  case H_sceKernelPowerLock:
  case H_sceKernelPowerUnlock:
  case H_sceKernelVolatileMemUnlock: RET(0);
  case H_sceKernelVolatileMemTryLock: {
    /* (type, *paddr, *psize) like PPSSPP KernelVolatileMemLock */
    if (A1) wr32(m, A1, 0x08400000u);
    if (A2) wr32(m, A2, 0x00400000u);
    RET(0);
  }
  case H_sceKernelVolatileMemLock: {
    // PSP volatile memory partition: 4 MB at 0x08400000
    if (A1) wr32(m, A1, 0x08400000u);
    if (A2) wr32(m, A2, 0x00400000u);
    machine_log(m, "[hle] VolatileMemLock -> addr=08400000 size=400000\n");
    RET(0);
  }

  /* ======================= scePower ======================= */
  case H_scePowerRegisterCallback: RET(0);
  case H_scePowerUnregisterCallback: RET(0);
  case H_scePowerSetCpuClockFrequency:
  case H_scePowerSetBusClockFrequency: RET(0);
  case H_scePower_nid_469989ad: RET(100); // battery life percent
  case H_scePower_nid_34f9c463: RET(1);   // onboard/charging

  /* ======================= sceCtrl ======================= */
  case H_sceCtrlSetSamplingMode: RET(0);
  case H_sceCtrlSetIdleCancelThreshold: RET(0);
  case H_sceCtrlPeekBufferPositive:
  case H_sceCtrlReadBufferPositive: {
    uint32_t buf = A0; int n = (int)A1;
    if (!buf) RET(0);
    uint32_t btns = m->sample.buttons;
    int lx = m->sample.lx, ly = m->sample.ly;
    if (btns && (m->hle_trace || getenv("OUTRUN_BUTTON_LOG"))) machine_log(m, "[ctrl] ReadBufferPositive buttons=%08x field=%llu\n", btns, (unsigned long long)m->fields);
    for (int i = 0; i < n && i < 4; i++) {
      wr32(m, buf + i * 16, (uint32_t)m->now_us);
      wr32(m, buf + i * 16 + 4, btns);
      wr8(m, buf + i * 16 + 8, lx); wr8(m, buf + i * 16 + 9, ly);
    }
    RET(n > 1 ? 1 : n);
  }

  /* ======================= sceDisplay ======================= */
  case H_sceDisplayGetVcount: RET(m->fields);
  case H_sceDisplaySetMode: RET(0);
  case H_sceDisplaySetFrameBuf: {
    uint32_t addr = A0, stride = A1, psm = A2;
    ge_set_framebuf(m, addr, stride, psm);
    RET(0);
  }
  case H_sceDisplayGetFramePerSec: {
    union { float f; uint32_t u; } v; v.f = 59.94005f; RET(v.u);
  }
  case H_sceDisplayWaitVblankStartMulti:
  case H_sceDisplayWaitVblankStartMultiCB: {
    if (!A0 || (int)A0<0) RET(0x800001fe);
    uint64_t until = m->fields+A0;
    if (id==H_sceDisplayWaitVblankStartMultiCB) run_pending_callbacks(m);
    while (!m->stop && m->fields<until) block_thread(m,W_VBLANK,0,0,0,0);
    RET(0);
  }
  case H_sceDisplayWaitVblank:
  case H_sceDisplayWaitVblankStart:
  case H_sceDisplayWaitVblankStartCB: {
    if (id == H_sceDisplayWaitVblankStartCB) run_pending_callbacks(m);
    uint64_t f0 = m->fields;
    while (m->fields == f0 && !m->stop) block_thread(m, W_VBLANK, 0, 0, 0, 0);
    RET(0);
  }

  /* ======================= sceGe_user ======================= */
  case H_sceGeEdramGetAddr: RET(0x04000000u);
  case H_sceGeEdramGetSize: RET(0x00200000u);
  case H_sceGeSetCallback: {
    uint32_t p = A0;
    if (p) {
      m->ge_signal_entry = rd32(m, p);
      m->ge_signal_arg = rd32(m, p + 4);
      m->ge_finish_entry = rd32(m, p + 8);
      m->ge_finish_arg = rd32(m, p + 12);
    }
    m->ge_cbid = 0x5000;
    machine_log(m, "[ge] SetCallback sig=%08x(%08x) fin=%08x(%08x)\n", m->ge_signal_entry, m->ge_signal_arg, m->ge_finish_entry, m->ge_finish_arg);
    RET(m->ge_cbid);
  }
  case H_sceGeUnsetCallback: m->ge_cbid = 0xffffffffu; RET(0);
  case H_sceGeListEnQueue:
  case H_sceGeListEnQueueHead: {
    int q = ge_list_enqueue(m, A0, A1, A2);
    if (m->hle_trace || q < 0) machine_log(m, "[ge] Enqueue list=%08x stall=%08x cbid=%x -> q=%d\n", A0, A1, A2, q);
    RET(q);
  }
  case H_sceGeListUpdateStallAddr: {
    int r = ge_list_update_stall(m, A0, A1);
    RET(r);
  }
  case H_sceGeListSync: RET(ge_list_sync(m, A0, A1));
  case H_sceGeDrawSync: ge_drawsync(m); RET(ge_list_sync(m, A0, A1));
  case H_sceGeContinue: ge_continue(m); RET(0);
  case H_sceGeBreak: RET(0);
  case H_sceGeSaveContext: {
    if (A0) { memset(gptr(m, A0), 0, 256); wr32(m, A0, 0x47544358u); }
    RET(0);
  }
  case H_sceGeRestoreContext: RET(0);
  case H_sceGeEdramSetAddrTranslation: RET(0);
  case H_sceGeGetCmd: {
    if (A1) wr32(m, A1, 0);
    RET(0);
  }

  /* ======================= sceAudio ======================= */
  case H_sceAudioOutput2Reserve:
    if (A0<17 || A0>4111) RET(0x80260006);
    ge_audio_reserve(m,8,(int)A0,0);
    RET(0);
  case H_sceAudioOutput2Release: ge_audio_release(m,8); RET(0);
  case H_sceAudioOutput2GetRestSample: RET(audio_ch_rest_length(m,8));
  case H_sceAudioOutput2ChangeLength:
    if (A0<17 || A0>4111) RET(0x80260006);
    ge_audio_set_len(m,8,A0); RET(0);
  case H_sceAudioOutput2OutputBlocking: {
    int samples=ge_audio_samples(m,8);
    if (!samples) RET(0x80260001);
    uint64_t due=audio_ch_busy_until(m,8);
    if (due && !m->stop) block_thread(m,W_AUDIO,0,0,0,due);
    if (!A1 || m->stop) RET(0);
    audio_capture(m,8,A1,1,(int)A0,(int)A0);
    block_thread(m,W_AUDIO,0,0,0,m->now_us+ge_audio_delay_us(m,8));
    RET(samples);
  }
  case H_sceAudioChReserve: {
    int ch = (int)A0;
    if (ch < 0) { ch = ge_audio_alloc_channel(m); if (ch < 0) RET(0x80268006); }
    ge_audio_reserve(m, ch, (int)A1, (int)A2);
    machine_log(m, "[audio] ChReserve -> ch=%d samples=%u fmt=%u\n", ch, A1, A2);
    RET(ch);
  }
  case H_sceAudioChRelease: { ge_audio_release(m, (int)A0); RET(0); }
  case H_sceAudioOutputBlocking:
  case H_sceAudioOutputPannedBlocking: {
    int ch = (int)A0;
    /* wait for any previous buffer on this channel to finish (virtual time) */
    for (;;) {
      uint64_t busy = audio_ch_busy_until(m, ch);
      if (!busy || m->stop) break;
      block_thread(m, W_AUDIO, 0, 0, 0, busy);
    }
    if (id == H_sceAudioOutputBlocking) audio_capture(m, ch, A2, 1, (int)A1, (int)A1);
    else audio_capture(m, ch, A3, 1, (int)A1, (int)A2);
    uint64_t us = ge_audio_delay_us(m, ch);
    { static int lg=0; if (lg++<20) machine_log(m, "[audio] OutputBlocking ch=%d samples_used=%d delay_us=%llu\n", ch, ge_audio_samples(m,ch), (unsigned long long)us); }
    if (us) { uint64_t until = m->now_us + us; while (m->now_us < until && !m->stop) block_thread(m, W_AUDIO, 0, 0, 0, until); }
    RET(0);
  }
  case H_sceAudioOutputPanned: {
    int r = audio_capture_nb(m, (int)A0, A3, (int)A1, (int)A2);
    RET(r);
  }
  case H_sceAudioChangeChannelConfig:
    audio_ch_set_format(m, (int)A0, (int)A1);
    RET(0);
  case H_sceAudioChangeChannelVolume:
    audio_ch_set_volume(m, (int)A0, (int)A1, (int)A2);
    RET(0);
  case H_sceAudioGetChannelRestLength: RET(audio_ch_rest_length(m, (int)A0));
  case H_sceAudioSetChannelDataLen: {
    ge_audio_set_len(m, (int)A0, (int)A1);
    { static int lg = 0; if (lg++ < 8) machine_log(m, "[audio] SetChannelDataLen ch=%u len=%u\n", A0, A1); }
    RET(0);
  }

  /* ======================= sceSasCore (real mixer in host/sas.c) ======================= */
  case H___sceSasInit: RET(sas_init(m, A0, (int)A1, (int)A2, (int)A3, (int)T0));
  case H___sceSasCore: sas_core(m, A0, A1); RET(0);
  case H___sceSasCoreWithMix: sas_core_with_mix(m, A0, A1, (int)A2, (int)A3); RET(0);
  case H___sceSasSetVoice: {
    int r = sas_set_voice(m, A0, (int)A1, A2, (int)A3, (int)T0);
    { static int lg = 0; if (lg++ < 40) machine_log(m, "[sas] SetVoice v=%u vag=%08x size=%u loop=%u -> %d\n", A1, A2, A3, T0, r); }
    RET(r);
  }
  case H___sceSasSetVoicePCM: RET(sas_set_voice_pcm(m, A0, (int)A1, A2, (int)A3, (int)T0));
  case H___sceSasSetPitch: RET(sas_set_pitch(m, A0, (int)A1, (int)A2));
  case H___sceSasSetVolume: RET(sas_set_volume(m, A0, (int)A1, (int)A2, (int)A3, (int)T0, (int)T1));
  case H___sceSasSetADSR: RET(sas_set_adsr(m, A0, (int)A1, (int)A2, (int)A3, (int)T0, (int)T1, (int)c->r[12]));
  case H___sceSasSetADSRmode: RET(sas_set_adsr_mode(m, A0, (int)A1, (int)A2, (int)A3, (int)T0, (int)T1, (int)c->r[12]));
  case H___sceSasSetSimpleADSR: RET(sas_set_simple_adsr(m, A0, (int)A1, A2, A3));
  case H___sceSasSetKeyOn: {
    int r = sas_key_on(m, A0, (int)A1);
    { static int lg = 0; if (lg++ < 40) machine_log(m, "[sas] KeyOn v=%u -> %08x\n", A1, (uint32_t)r); }
    RET(r);
  }
  case H___sceSasSetKeyOff: RET(sas_key_off(m, A0, (int)A1));
  case H___sceSasSetNoise: RET(sas_set_noise(m, A0, (int)A1, (int)A2));
  case H___sceSasSetSL: RET(sas_set_sl(m, A0, (int)A1, (int)A2));
  case H___sceSasSetPause: RET(sas_set_pause(m, A0, A1, (int)A2));
  case H___sceSasSetGrain: RET(sas_set_grain(m, A0, (int)A1));
  case H___sceSasSetOutputmode: RET(sas_set_output_mode(m, A0, (int)A1));
  case H___sceSasRevType: RET(sas_rev_type(m, A0, (int)A1));
  case H___sceSasRevParam: RET(sas_rev_param(m, A0, (int)A1, (int)A2));
  case H___sceSasRevVON: RET(sas_rev_von(m, A0, (int)A1, (int)A2));
  case H___sceSasRevEVOL: RET(sas_rev_evol(m, A0, (int)A1, (int)A2));
  case H___sceSasGetGrain: RET(sas_get_grain(m, A0));
  case H___sceSasGetOutputmode: RET(sas_get_output_mode(m, A0));
  case H___sceSasGetEnvelopeHeight: RET(sas_get_envelope_height(m, A0, (int)A1));
  case H___sceSasGetAllEnvelopeHeights: {
    for (int i = 0; i < 32; i++) wr32(m, A1 + (uint32_t)i * 4, (uint32_t)sas_get_envelope_height(m, A0, i));
    RET(0);
  }
  case H___sceSasGetPauseFlag: RET(sas_get_pause_flag(m, A0));
  case H___sceSasGetEndFlag: RET(sas_get_end_flag(m, A0));

  /* ======================= sceUmdUser ======================= */
  case H_sceUmdCheckMedium: RET(1);
  case H_sceUmdGetDriveStat: RET(0x32);
  case H_sceUmdWaitDriveStat:
  case H_sceUmdWaitDriveStatCB: RET(0x32);
  case H_sceUmdGetErrorStat: RET(0);
  case H_sceUmdDeactivate: RET(0);
  case H_sceUmdUnRegisterUMDCallBack: RET(0);
  case H_sceUmdActivate: RET(0);
  case H_sceUmdRegisterUMDCallBack: {
    machine_log(m, "[hle] UmdRegisterUMDCallBack %x\n", A0);
    if (m->io) hashi_psp_io_set_umd_cb(m->io, A0);
    RET(0);
  }

  /* ======================= sceAtrac3plus ======================= */
  case H_sceAtracGetAtracID: {
    if (A0!=0x1000 && A0!=0x1001) RET(0x80630004);
    for (int i=0;i<8;i++) if (!at_st[i].used) {
      at_st[i]=(AtState){.used=1,.codec=(int)A0,.spf=A0==0x1000?2048:1024};
      RET(i);
    }
    RET(0x80630003);
  }
  case H_sceAtracLowLevelInitDecoder: {
    if (A0>=8 || !at_st[A0].used || !A1) RET(0x80630005);
    AtState* a=&at_st[A0];
    int src=rd32(m,A1),dst=rd32(m,A1+4),size=rd32(m,A1+8);
    machine_log(m,"[atrac] lowlevel id=%d codec=%x channels=%d to %d bytes=%d\n",A0,a->codec,src,dst,size);
    if (src<1 || src>2 || dst<1 || dst>2 || size<=0 || size>4096) RET(0x80630004);
    if (a->dec) atrac_decoder_free(a->dec);
    a->dec=atrac_decoder_create(a->codec,src,44100,size);
    a->ch=dst; a->frame=size;
    RET(a->dec ? 0 : 0x80630004);
  }
  case H_sceAtracLowLevelDecode: {
    if (A0>=8 || !at_st[A0].used || !A1 || !A2 || !A3 || !T0) RET(0x80630005);
    AtState* a=&at_st[A0];
    wr32(m,A2,0); wr32(m,T0,0);
    if (!a->dec) RET(0x80630004);
    int frames=atrac_decoder_decode(a->dec,gptr(m,A1),a->frame,(int16_t*)gptr(m,A3),a->ch,a->spf);
    if (frames<0) { machine_fatal(m,"invalid ATRAC packet id=%d bytes=%u",A0,a->frame); RET(0x80630002); }
    wr32(m,A2,a->frame); wr32(m,T0,frames*a->ch*2);
    if (++a->sample<=3) machine_log(m,"[atrac] id=%u decoded frames=%d\n",A0,frames);
    RET(0);
  }
  case H_sceAtracReinit: {
    if (A0+2*A1>12) RET(0x80630011);
    for (int i=0;i<8;++i) if (at_st[i].used) RET(0x80630003);
    memset(at_st,0,sizeof(at_st));
    RET(0);
  }
  case H_sceAtracSetDataAndGetID: { RET(atrac_set_data(m, A0, A1)); }
  case H_sceAtracGetStreamDataInfo: { RET(atrac_stream_info(m, A0, A1, A2, A3)); }
  case H_sceAtracAddStreamData: { RET(atrac_add_stream(m, A0, A1)); }
  case H_sceAtracDecodeData: { RET(atrac_decode(m, A0, A1, A2, A3, T0)); }
  case H_sceAtracGetRemainFrame: { int32_t rv=(int32_t)atrac_remain(m, A0); if (A1) wr32(m, A1, (uint32_t)rv); { static int lg=0; if (lg++<30) machine_log(m, "[atrac] GetRemainFrame id=%u -> %d\n", A0, rv); } RET(0); }
  case H_sceAtracGetSecondBufferInfo: { if (A1) wr32(m, A1, 0); if (A2) wr32(m, A2, 0); RET(0); }
  case H_sceAtracSetSecondBuffer: RET(0);
  case H_sceAtracSetLoopNum: {
    if (A0 < 8 && at_st[A0].used) { if (!at_st[A0].hasloop) { machine_log(m, "[atrac] SetLoopNum id=%u -> NO_LOOP\n", A0); RET(0x80630021); } at_st[A0].loopnum = A1; RET(0); }
    RET(0x80630005);
  }
  case H_sceAtracGetLoopStatus: {
    if (A0 < 8 && at_st[A0].used) { if (A1) wr32(m, A1, at_st[A0].loopnum); if (A2) wr32(m, A2, at_st[A0].hasloop); { static int lg=0; if (lg++<20) machine_log(m, "[atrac] GetLoopStatus id=%u loopnum=%u hasloop=%u\n", A0, at_st[A0].loopnum, at_st[A0].hasloop); } RET(0); }
    RET(0x80630005);
  }
  case H_sceAtracReleaseAtracID: {
    if (A0 < 8) {
      if (at_st[A0].dec) atrac_decoder_free(at_st[A0].dec);
      free(at_st[A0].decbuf);
      memset(&at_st[A0], 0, sizeof at_st[A0]);
    }
    RET(0);
  }
  case H_sceAtrac3plus_nid_eca32a99: { static int lg=0; if (lg++<30) machine_log(m, "[atrac] IsSecondBufferNeeded id=%u -> 0\n", A0); RET(0); }
  case H_sceAtracGetBufferInfoForResetting: {
    if (A0 >= 8 || !at_st[A0].used) RET(0x80630005);
    AtState* st = &at_st[A0];
    if (A1) { wr32(m, A1, st->srcbuf); wr32(m, A1 + 4, st->vdec); }
    RET(0);
  }
  case H_sceAtracResetPlayPosition: {
    if (A0 >= 8 || !at_st[A0].used) RET(0x80630005);
    AtState* st = &at_st[A0];
    uint32_t sample = A1;
    st->sample = sample; st->done = 0;
    uint32_t fr = (sample + st->delay) / (st->spf ? st->spf : 1);
    st->vdec = st->dataoff + fr * st->frame;
    if (st->stream) { st->loaded = st->vdec; st->filepos = st->vdec; }
    { static int lg = 0; if (lg++ < 20) machine_log(m, "[atrac] ResetPlayPosition id=%u sample=%u vdec=%u\n", A0, sample, st->vdec); }
    RET(0);
  }
  case H_sceAtracGetNextDecodePosition: {
    if (A0 >= 8 || !at_st[A0].used) RET(0x80630005);
    if (A1) wr32(m, A1, at_st[A0].vdec);
    RET(0);
  }
  case H_sceAtracGetInternalErrorInfo: {
    if (A1) { memset(gptr(m, A1), 0, 16); wr32(m, A1, 0xffffffffu); }
    RET(0);
  }

  /* ======================= sceMpeg / scePsmf (host/mpeg.c) ======================= */
  case H_sceMpegInit: RET(0);
  case H_sceMpegFinish: RET(0);
  case H_sceMpegQueryMemSize: RET(mpeg_query_mem_size());
  case H_sceMpegRingbufferQueryMemSize: RET(mpeg_ring_query_mem_size(A0));
  case H_sceMpegRingbufferConstruct: RET(mpeg_ring_construct(m, A0, A1, A2, A3, T0, c->r[9]));
  case H_sceMpegRingbufferDestruct: RET(0);
  case H_sceMpegRingbufferPut: RET(mpeg_ring_put(m, c, A0, A1, A2));
  case H_sceMpegRingbufferAvailableSize: RET(mpeg_ring_available(m, A0));
  case H_sceMpegCreate: RET(mpeg_create(m, A0, A1, A2, A3, T0));
  case H_sceMpegDelete: RET(mpeg_delete(m, A0));
  case H_sceMpegRegistStream: RET(mpeg_regist_stream(m, A0, A1, A2));
  case H_sceMpegUnRegistStream: RET(mpeg_unregist_stream(m, A0, A1));
  case H_sceMpegFlushAllStream: RET(mpeg_flush_all(m, A0));
  case H_sceMpegMallocAvcEsBuf: RET(1);
  case H_sceMpegFreeAvcEsBuf: RET(0);
  case H_sceMpegQueryStreamSize: RET(mpeg_query_stream_size(m, A0, A1));
  case H_sceMpegQueryStreamOffset: RET(mpeg_query_stream_offset(m, A0, A1, A2));
  case H_sceMpegQueryAtracEsSize: RET(mpeg_atrac_es_size(m, A0, A1, A2));
  case H_sceMpegInitAu: RET(mpeg_init_au(m, A0, A1, A2));
  case H_sceMpegGetAvcAu: RET(mpeg_get_avc_au(m, A0, A1, A2, A3));
  case H_sceMpegGetAtracAu: RET(mpeg_get_atrac_au(m, A0, A1, A2, A3));
  case H_sceMpegAvcDecode: RET(mpeg_avc_decode(m, A0, A1, A2, A3, T0));
  case H_sceMpegAvcDecodeMode: RET(mpeg_avc_decode_mode(m, A0, A1));
  case H_sceMpegAvcDecodeStop: { if (A3) wr32(m, A3, 0); RET(0); }
  case H_sceMpegAtracDecode: RET(mpeg_atrac_decode(m, A0, A1, A2, A3));
  case H_scePsmfSetPsmf: RET(psmf_set(m, A0, A1));
  case H_scePsmfGetNumberOfStreams: RET(psmf_num_streams(m, A0));
  case H_scePsmfGetNumberOfSpecificStreams: RET(psmf_num_specific(m, A0, A1));
  case H_scePsmfSpecifyStreamWithStreamType: RET(psmf_specify(m, A0, A1, A2));
  case H_scePsmfGetVideoInfo: RET(psmf_video_info(m, A0, A1));
  case H_scePsmfGetAudioInfo: RET(psmf_audio_info(m, A0, A1));

  /* ======================= sceUtility ======================= */
  case H_sceUtilityLoadModule:
  case H_sceUtilityUnloadModule: RET(0);
  case H_sceUtilityGetSystemParamInt: {
    uint32_t out = A1; int val = 0;
    if (A0 == 1) val = 0;        // adhoc channel
    else if (A0 == 3) val = 1;   // date format MMDDYYYY
    else if (A0 == 8) val = 1;   // language: English
    else if (A0 == 9) val = 1;   // button confirm: cross
    if (out) wr32(m, out, (uint32_t)val);
    RET(0);
  }
  case H_sceUtilityGetSystemParamString: {
    const char* s = (A0 == 1) ? "Nimbus" : "en";
    if (A1 && A2) { strncpy((char*)gptr(m, A1), s, A2 - 1); ((char*)gptr(m, A1))[A2 - 1] = 0; }
    RET(0);
  }
  case H_sceUtilitySavedataInitStart: {
    char game[16], save[24], file[16];
    uint32_t p = A0;
    sav_state.status = 1; sav_state.polls = 0; sav_state.updates = 0; sav_state.params = p;
    sav_state.mode = rd32(m, p + 0x30);
    gstr(m, p + 0x3C, game, 13); gstr(m, p + 0x4C, save, 20); gstr(m, p + 0x64, file, 13);
    machine_log(m, "[savedata] InitStart mode=%u game='%s' save='%s' file='%s' dataBuf=%08x bufSize=%x dataSize=%x\n",
                sav_state.mode, game, save, file, rd32(m, p + 0x74), rd32(m, p + 0x78), rd32(m, p + 0x7C));
    RET(0);
  }
  case H_sceUtilitySavedataGetStatus: {
    if (sav_state.status == 1) { sav_state.polls++; if (sav_state.polls >= 2) { sav_state.status = 2; sav_state.polls = 0; } }
    else if (sav_state.status == 4) { sav_state.polls++; if (sav_state.polls >= 2) { sav_state.status = 0; sav_state.polls = 0; } }
    RET(sav_state.status);
  }
  case H_sceUtilitySavedataUpdate: {
    if (sav_state.status == 2) {
      sav_state.updates++;
      if (sav_state.updates >= 2) { sav_do_operation(m); sav_state.status = 3; }
    }
    RET(0);
  }
  case H_sceUtilitySavedataShutdownStart: {
    if (sav_state.status == 3 || sav_state.status == 0) { sav_state.status = 4; sav_state.polls = 0; }
    RET(0);
  }
  case H_sceUtilityOskInitStart: {
    osk_status = 1; osk_polls = 0; osk_updates = 0; osk_params = A0;
    uint32_t cnt = A0 ? rd32(m, A0 + 0x30) : 0, dat = A0 ? rd32(m, A0 + 0x34) : 0;
    machine_log(m, "[osk] InitStart params=%08x size=%x count=%u data=%08x\n", A0, A0 ? rd32(m, A0) : 0, cnt, dat);
    for (uint32_t i = 0; i < cnt && i < 4; i++) {
      uint32_t e = dat + i * 0x34;
      machine_log(m, "[osk] field %u lang=%08x type=%08x lines=%u desc=%08x in=%08x outlen=%u out=%08x limit=%u result=%u\n", i,
        rd32(m,e+8), rd32(m,e+0x10), rd32(m,e+0x14), rd32(m,e+0x1c), rd32(m,e+0x20), rd32(m,e+0x24), rd32(m,e+0x28), rd32(m,e+0x30), rd32(m,e+0x2c));
    }
    RET(0);
  }
  case H_sceUtilityOskGetStatus: {
    if (osk_status == 1) { osk_polls++; if (osk_polls >= 2) { osk_status = 2; osk_polls = 0; } }
    else if (osk_status == 4) { osk_polls++; if (osk_polls >= 2) { osk_status = 0; osk_polls = 0; } }
    { static int lg=0; if (lg++<20) machine_log(m, "[osk] GetStatus -> %d\n", osk_status); }
    RET(osk_status);
  }
  case H_sceUtilityOskUpdate: {
    if (osk_status == 2) {
      osk_updates++;
      if (osk_updates >= 2) {
        uint32_t cnt = rd32(m, osk_params + 0x30), dat = rd32(m, osk_params + 0x34);
        for (uint32_t i = 0; i < cnt && i < 16; i++) {
          uint32_t e = dat + i * 0x34;
          uint32_t outlen = rd32(m, e + 0x24), out = rd32(m, e + 0x28), limit = rd32(m, e + 0x30);
          if (out && outlen) {
            uint32_t maxc = outlen - 1;
            if (limit && limit < maxc) maxc = limit;
            uint32_t k = 0;
            while (k < maxc && m->nickname[k]) {
              if (k + 1 == maxc && (m->nickname[k] & 0xfc00u) == 0xd800u) break;
              wr16(m, out + k * 2, m->nickname[k]);
              k++;
            }
            wr16(m, out + k * 2, 0);
          }
          wr32(m, e + 0x2c, 2); // RESULT_CHANGED
        }
        wr32(m, osk_params + 0x1c, 0);
        machine_log(m, "[osk] nickname entered\n");
        osk_status = 3;
      }
    }
    RET(0);
  }
  case H_sceUtilityOskShutdownStart: {
    machine_log(m, "[osk] ShutdownStart (status %d)\n", osk_status);
    if (osk_status == 3 || osk_status == 0) { osk_status = 4; osk_polls = 0; }
    RET(0);
  }
  case H_sceUtilityMsgDialogInitStart:
  case H_sceUtilityMsgDialogUpdate:
  case H_sceUtilityMsgDialogGetStatus:
  case H_sceUtilityMsgDialogShutdownStart:
  case H_sceUtilityNetconfInitStart:
  case H_sceUtilityNetconfUpdate:
  case H_sceUtilityNetconfGetStatus:
  case H_sceUtilityNetconfShutdownStart:
  case H_sceUtility_nid_0251b134:
  case H_sceUtility_nid_24ac31eb:
  case H_sceUtility_nid_32e32dcb:
  case H_sceUtility_nid_4aecd179:
  case H_sceUtility_nid_86a03a27:
  case H_sceUtility_nid_ab083ea9:
  case H_sceUtility_nid_b57e95d9:
  case H_sceUtility_nid_d81957b7:
  case H_sceUtility_nid_f9e0008c: RET(0);

  /* ======================= misc services ======================= */
  case H_sceRtcGetCurrentClockLocalTime: {
    uint32_t p = A0;
    if (p) {
      wr16(m, p, 2026); wr16(m, p + 2, 12); wr16(m, p + 4, 17);
      wr16(m, p + 6, 1); wr16(m, p + 8, 30); wr16(m, p + 10, 0);
      wr32(m, p + 12, 0);
    }
    RET(0);
  }
  case H_sceRtcGetTime_t: {
    uint32_t now = 1797465600u + (uint32_t)(m->now_us / 1000000u);
    if (A0) wr32(m, A0, now);
    RET(now);
  }
  case H_sceRtcGetCurrentTick: {
    uint64_t tick = (uint64_t)62135596800000000ull / 1000ull + m->now_us;
    if (A0) { wr32(m, A0, (uint32_t)tick); wr32(m, A0 + 4, (uint32_t)(tick >> 32)); }
    RET(0);
  }
  case H_sceImposeSetLanguageMode: RET(0);
  case H_sceNetInit:
  case H_sceNetTerm:
  case H_sceNetAdhocInit:
  case H_sceNetAdhocTerm:
  case H_sceNetAdhocPdpCreate:
  case H_sceNetAdhocPdpDelete:
  case H_sceNetAdhocPdpSend:
  case H_sceNetAdhocPdpRecv:
  case H_sceNetAdhocctlInit:
  case H_sceNetAdhocctlTerm:
  case H_sceNetAdhocctlAddHandler:
  case H_sceNetAdhocctlDisconnect:
  case H_sceNetAdhocctlGetState:
  case H_sceNetAdhocctlGetParameter:
  case H_sceNetAdhocMatchingInit:
  case H_sceNetAdhocMatchingTerm:
  case H_sceNetAdhocMatchingCreate:
  case H_sceNetAdhocMatchingDelete:
  case H_sceNetAdhocMatchingStart:
  case H_sceNetAdhocMatchingStop:
  case H_sceNetAdhocMatchingSelectTarget:
  case H_sceNetAdhocMatchingCancelTargetWithOpt:
  case H_sceNetAdhocMatchingSetHelloOpt:
  case H_sceNetAdhocMatchingSendData:
  case H_sceNetAdhocctlScan:
  case H_sceNetAdhocctlConnect:
  case H_sceNetAdhocctlJoin:
  case H_sceNetAdhocctlCreate:
  case H_sceNetAdhocctlDelHandler:
  case H_sceNetAdhocctlGetScanInfo:
  case H_sceNetAdhocMatching_nid_ea3c6108: RET(0);
  case H_sceNetAdhocPollSocket: {
    if (A1) wr32(m, A1, 0);
    if (A2) wr32(m, A2, 0);
    if (A3) wr32(m, A3, 0);
    RET(0);
  }
  case H_sceWlanGetSwitchState: {
    if (A0) wr32(m, A0, 1);
    RET(0);
  }
  case H_sceNetGetLocalEtherAddr:
  case H_sceWlanGetEtherAddr: {
    if (A0) { uint8_t mac[6] = {0x02, 0x4e, 0x49, 0x4d, 0x42, 0x55}; memcpy(gptr(m, A0), mac, 6); }
    RET(0);
  }
  case H_sceNetEtherNtostr: {
    if (A1) snprintf((char*)gptr(m, A1), 32, "02:4e:49:4d:42:55");
    RET(0);
  }
  case H_sceNetAdhocctlGetPeerList:
  case H_sceNetAdhocctlGetPeerInfo:
  case H_sceNetAdhocctlGetNameByAddr: RET(0);

  /* sceLibFont stubs */
  case H_sceFontNewLib: RET(0x09ff0000u);
  case H_sceFontDoneLib:
  case H_sceFontClose: RET(0);
  case H_sceFontOpenUserMemory: RET(0x09ff1000u);
  case H_sceFontOpen: RET(0x09ff1000u);
  case H_sceFontGetNumFontList: RET(1);
  case H_sceFontGetFontList: RET(0);
  case H_sceFontGetFontInfo: RET(0);
  case H_sceFontGetCharGlyphImage_Clip:
  case H_sceFontGetCharGlyphImage: RET(0);
  case H_sceFontSetAltCharacterCode: RET(0);
  case H_sceFontGetCharInfo: RET(0);

  case H_sceDmacMemcpy: {
    uint32_t dst = A0, src = A1, n = A2;
    if (n && n < 0x08000000u) memmove(gptr(m, dst), gptr(m, src), n);
    RET(0);
  }
  case H_scePspNpDrm_user_nid_08d98894:
  case H_scePspNpDrm_user_nid_a1336091: RET(0);

  default: ;
    static unsigned unhandled[1024];
    if (id>=1024 || unhandled[id]++ < 3) machine_log(m, "[hle] UNHANDLED %s.%s nid=%08x args=%08x,%08x,%08x,%08x\n", imp->lib, imp->name, nid, A0, A1, A2, A3);
    RET(0);
  }
}

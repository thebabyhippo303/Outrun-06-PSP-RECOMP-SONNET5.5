/* GE decode + Eye of Providence presentation + X11 window + PNG snapshots.
 * Host features: clean performance HUD (F1), internal resolution selector (F2),
 * fullscreen toggle (F11 / Alt+Enter), aspect-preserving window scaling.
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <math.h>
#include <png.h>
#include <X11/Xlib.h>
#include <X11/XKBlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include "host.h"
#include "nimbus_ge_decoder.h"
#include "providence/eop.h"
#include "hud_font.h"
#include "audio.h"

#define WWIN 960
#define HWIN 544
#define MAX_SCALE 8
static const int kScaleSteps[] = { 1, 2, 3, 4, 6, 8 };

typedef struct HostGe {
  NgeDecoder* dec;
  NgeFramePool* pool;
  EopContext* eop;
  NgeMem mem;
  uint8_t* rgb;
  int rw, rh;
  uint32_t fb_addr, fb_stride, fb_psm;
  int fb_valid;
  uint32_t pending_fb_addr, pending_fb_stride, pending_fb_psm;
  int pending_fb;
  uint32_t next_list_id;
  HostGeList lists[HOST_MAX_LISTS];
  uint64_t frame_seq;
  uint64_t submitted, refused, pictures, unsupported_total;
  // X11
  Display* dpy;
  Window win;
  GC gc;
  XImage* img;
  uint32_t* xbuf;
  int has_win, focused, pad_connected, paused;
  uint8_t held[256];
  char notice[48];
  uint64_t notice_until;
  OrGamepad* pad;
  int win_w, win_h;
  int base_w, base_h;
  int fullscreen;
  int hud;
  Atom wm_delete;
  unsigned long col_bg, col_text, col_good, col_dim;
  // performance metrics
  uint64_t last_draws, last_cmds, draw_fields, display_repeats, timed_out;
  uint64_t sample_ns, sample_fields, sample_draws;
  uint64_t stats_ns, stats_fields, stats_draws, stats_readbacks;
  uint64_t last_draw_ns, draw_ns[512];
  int draw_times, redraw, valid_picture;
  double field_hz, draw_fps, draw_ms;
  int scale;
} HostGe;

/* ---- decoder memory callbacks (28-bit GE addresses) ---- */
static int ge_range_ok(uint32_t off, uint32_t n) {
  if (off >= 0x00010000u && off < 0x00014000u && n <= 0x00014000u - off) return 1;
  if (off >= 0x04000000u && off < 0x04200000u && n <= 0x04200000u - off) return 1;
  if (off >= 0x08000000u && off < 0x0A000000u && n <= 0x0A000000u - off) return 1;
  return 0;
}
static int nge_read_cb(void* u, uint32_t addr, void* dst, uint32_t n) {
  HostMachine* m = u;
  uint32_t off = addr & 0x3FFFFFFFu;
  if (!ge_range_ok(off, n)) return -1;
  memcpy(dst, m->fastmem + off, n);
  return 0;
}
static int nge_write_cb(void* u, uint32_t addr, const void* src, uint32_t n) {
  HostMachine* m = u;
  uint32_t off = addr & 0x3FFFFFFFu;
  if (!ge_range_ok(off, n)) return -1;
  memcpy(m->fastmem + off, src, n);
  return 0;
}
static const void* nge_peek_cb(void* u, uint32_t addr, uint32_t n) {
  HostMachine* m = u;
  uint32_t off = addr & 0x3FFFFFFFu;
  if (!ge_range_ok(off, n)) return NULL;
  return m->fastmem + off;
}

/* ---- tiny PNG writer ---- */
void ge_save_png(const char* path, const uint8_t* rgba, int w, int h) {
  FILE* fp = fopen(path, "wb");
  if (!fp) { perror(path); return; }
  png_structp png = png_create_write_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
  if (!png) { fclose(fp); return; }
  png_infop info = png_create_info_struct(png);
  if (!info || setjmp(png_jmpbuf(png))) { fclose(fp); return; }
  png_init_io(png, fp);
  png_set_IHDR(png, info, (png_uint_32)w, (png_uint_32)h, 8, PNG_COLOR_TYPE_RGB, PNG_INTERLACE_NONE,
               PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);
  png_write_info(png, info);
  uint8_t* row = malloc((size_t)w * 3);
  if (!row) { fclose(fp); return; }
  for (int y = 0; y < h; y++) {
    const uint8_t* s = rgba + (size_t)y * w * 4;
    for (int x = 0; x < w; x++) { row[x * 3] = s[x * 4]; row[x * 3 + 1] = s[x * 4 + 1]; row[x * 3 + 2] = s[x * 4 + 2]; }
    png_write_row(png, row);
  }
  free(row);
  png_write_end(png, NULL);
  png_destroy_write_struct(&png, &info);
  fclose(fp);
}

static uint64_t g_now_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000ull + (uint64_t)ts.tv_nsec / 1000000ull;
}

static unsigned long rgb_pixel(Display* dpy, int scr, uint8_t r, uint8_t g, uint8_t b) {
  XColor c;
  c.red = (unsigned short)r * 257; c.green = (unsigned short)g * 257; c.blue = (unsigned short)b * 257;
  c.flags = DoRed | DoGreen | DoBlue;
  if (XAllocColor(dpy, DefaultColormap(dpy, scr), &c)) return c.pixel;
  return WhitePixel(dpy, scr);
}

/* ---- X11 window ---- */
static void present_ensure_image(HostGe* g, int w, int h) {
  if (w < 1) w = 1;
  if (h < 1) h = 1;
  if (g->img && g->win_w == w && g->win_h == h) return;
  int scr = DefaultScreen(g->dpy);
  g->redraw = 1;
  if (g->img) { g->img->data = NULL; XDestroyImage(g->img); g->img = NULL; }
  free(g->xbuf); g->xbuf = NULL;
  g->win_w = w; g->win_h = h;
  g->xbuf = calloc((size_t)w * (size_t)h, sizeof(uint32_t));
  if (!g->xbuf) { g->win_w = g->win_h = 0; return; }
  g->img = XCreateImage(g->dpy, DefaultVisual(g->dpy, scr), (unsigned)DefaultDepth(g->dpy, scr), ZPixmap, 0,
                        (char*)g->xbuf, (unsigned)w, (unsigned)h, 32, w * 4);
}

static void present_toggle_fullscreen(HostMachine* m);

void present_init(HostMachine* m) {
  HostGe* g = m->ge;
  if (!g || m->headless) return;
  g->dpy = XOpenDisplay(NULL);
  if (!g->dpy) { machine_fatal(m, "Cannot open the X11 display. For offscreen runs use --headless."); return; }
  int scr = DefaultScreen(g->dpy);
  g->base_w = m->win_w > 0 ? m->win_w : WWIN;
  g->base_h = m->win_h > 0 ? m->win_h : HWIN;
  g->win_w = g->base_w; g->win_h = g->base_h;
  g->win = XCreateSimpleWindow(g->dpy, RootWindow(g->dpy, scr), 0, 0, (unsigned)g->base_w, (unsigned)g->base_h, 0,
                               BlackPixel(g->dpy, scr), BlackPixel(g->dpy, scr));
  XStoreName(g->dpy, g->win, "Hunter x Hunter - Wonder Adventure - Nimbus Recomp (Kit07)");
  XSelectInput(g->dpy, g->win, KeyPressMask | KeyReleaseMask | ExposureMask | StructureNotifyMask | FocusChangeMask);
  g->wm_delete = XInternAtom(g->dpy, "WM_DELETE_WINDOW", False);
  Bool detectable = False;
  XkbSetDetectableAutoRepeat(g->dpy, True, &detectable);
  XSetWMProtocols(g->dpy, g->win, &g->wm_delete, 1);
  g->gc = XCreateGC(g->dpy, g->win, 0, NULL);
  g->col_bg = rgb_pixel(g->dpy, scr, 12, 14, 18);
  g->col_text = rgb_pixel(g->dpy, scr, 232, 238, 244);
  g->col_good = rgb_pixel(g->dpy, scr, 120, 230, 150);
  g->col_dim = rgb_pixel(g->dpy, scr, 150, 160, 172);
  g->hud = m->start_hud ? 1 : 0;
  present_ensure_image(g, g->base_w, g->base_h);
  XMapWindow(g->dpy, g->win);
  XFlush(g->dpy);
  g->has_win = g->focused = 1;
  if (!m->disable_gamepad) {
    g->pad = or_pad_open();
    if (!g->pad) machine_log(m, "[input] SDL3 unavailable, using keyboard\n");
  }
  if (m->start_fullscreen) present_toggle_fullscreen(m);
}

static void present_toggle_fullscreen(HostMachine* m) {
  HostGe* g = m->ge;
  if (!g || !g->has_win) return;
  g->fullscreen = !g->fullscreen;
  Atom wm_state = XInternAtom(g->dpy, "_NET_WM_STATE", False);
  Atom fs = XInternAtom(g->dpy, "_NET_WM_STATE_FULLSCREEN", False);
  XEvent e;
  memset(&e, 0, sizeof e);
  e.type = ClientMessage;
  e.xclient.window = g->win;
  e.xclient.message_type = wm_state;
  e.xclient.format = 32;
  e.xclient.data.l[0] = g->fullscreen ? 1 : 0; /* _NET_WM_STATE_ADD / _REMOVE */
  e.xclient.data.l[1] = (long)fs;
  e.xclient.data.l[2] = 0;
  XSendEvent(g->dpy, DefaultRootWindow(g->dpy), False, SubstructureRedirectMask | SubstructureNotifyMask, &e);
  if (!g->fullscreen) {
    /* restore the default windowed size */
    XMoveResizeWindow(g->dpy, g->win, 0, 0, (unsigned)g->base_w, (unsigned)g->base_h);
  }
  XFlush(g->dpy);
  machine_log(m, "[host] fullscreen %s\n", g->fullscreen ? "on" : "off");
}

static void present_set_scale(HostMachine* m, int scale) {
  HostGe* g = m->ge;
  if (scale == g->scale) return;
  int previous = g->scale;
  eop_close(g->eop);
  g->eop = eop_open("psp", (unsigned)scale);
  if (!g->eop) {
    machine_log(m, "[host] cannot switch to %dx: %s\n", scale, eop_last_error());
    scale = previous;
    g->eop = eop_open("psp", (unsigned)scale);
    if (!g->eop) { machine_fatal(m, "Cannot reopen renderer: %s", eop_last_error()); return; }
  }
  g->scale = m->scale = scale;
  nge_dec_invalidate_mem(g->dec);
  g->valid_picture = 0;
  g->stats_ns = 0;
  g->draw_times = 0;
  g->sample_ns = g->last_draw_ns = m->pace_deadline_ns = 0;
  machine_log(m, "[host] internal resolution %dx (%dx%d)\n", scale, 480*scale, 272*scale);
}

static void present_cycle_scale(HostMachine* m) {
  size_t count = sizeof kScaleSteps / sizeof *kScaleSteps;
  for (size_t i = 0; i < count; ++i)
    if (m->scale == kScaleSteps[i]) { present_set_scale(m, kScaleSteps[(i+1)%count]); return; }
}

/* Keep short taps visible to the guest's next controller poll. */
static uint64_t g_press_at[32];
static uint64_t g_rel_at[32];
static uint8_t g_rel_pending[32];
static int g_rel_n;
static int bit_index(uint32_t bit) { int i = 0; while (bit && i < 31) { bit >>= 1; i++; } return i; }
static void key_event(HostMachine* m, KeySym ks, int down) {
  uint32_t bit = 0;
  switch (ks) {
    case XK_i: case XK_I: bit = 1u<<16; break;
    case XK_l: case XK_L: bit = 1u<<17; break;
    case XK_k: case XK_K: bit = 1u<<18; break;
    case XK_j: case XK_J: bit = 1u<<19; break;
    case XK_Left: bit = 0x80; break;
    case XK_Right: bit = 0x20; break;
    case XK_Up: bit = 0x10; break;
    case XK_Down: bit = 0x40; break;
    case XK_z: case XK_Z: case XK_space: bit = 0x4000; break; // Cross
    case XK_x: case XK_X: bit = 0x2000; break;                 // Circle
    case XK_a: case XK_A: bit = 0x8000; break;                 // Square
    case XK_s: case XK_S: bit = 0x1000; break;                 // Triangle
    case XK_Return: bit = 0x008; break;                        // Start
    case XK_BackSpace: bit = 0x001; break;                     // Select
    case XK_q: case XK_Q: bit = 0x100; break;                  // L
    case XK_e: case XK_E: bit = 0x200; break;                  // R
    case XK_Escape: machine_stop(m, 0); return;
    default: return;
  }
  int idx = bit_index(bit);
  uint64_t now = g_now_ms();
  if (down) {
    m->pad_buttons |= bit;
    g_press_at[idx] = now;
    g_rel_pending[idx] = 0;
  } else {
    if (!(m->pad_buttons & bit)) return;
    if (now - g_press_at[idx] >= 35) {
      m->pad_buttons &= ~bit;
      g_rel_pending[idx] = 0;
    } else {
      g_rel_pending[idx] = 1;
      g_rel_at[idx] = g_press_at[idx] + 35;
      g_rel_n++;
    }
  }
}

static void sound_key(HostMachine* m, KeySym key) {
  HostGe* g = m->ge;
  if (m->no_audio) {
    snprintf(g->notice, sizeof g->notice, "AUDIO DISABLED AT LAUNCH");
  } else {
    if (key == XK_m) m->muted = !m->muted;
    else {
      m->muted = 0;
      m->volume += key == XK_bracketleft ? -5 : 5;
      if (m->volume < 0) m->volume = 0;
      if (m->volume > 100) m->volume = 100;
    }
    if (key == XK_m || m->volume == 0) audio_reset_output();
    if (m->muted || !m->volume) snprintf(g->notice, sizeof g->notice, "MUTED");
    else snprintf(g->notice, sizeof g->notice, "VOLUME %d%%", m->volume);
  }
  g->notice_until = g_now_ms() + 1400;
  g->redraw = 1;
  machine_log(m, "[host] %s\n", g->notice);
}

void present_pump(HostMachine* m) {
  HostGe* g = m->ge;
  if (!g || !g->has_win) return;
  { uint64_t now = g_now_ms();
    for (int i = 0; i < 32; i++) {
      if (g_rel_pending[i] && now >= g_rel_at[i]) {
        m->pad_buttons &= ~(1u << i);
        g_rel_pending[i] = 0;
        if (g_rel_n > 0) g_rel_n--;
      }
    }
  }
  while (XPending(g->dpy)) {
    XEvent ev;
    XNextEvent(g->dpy, &ev);
    if (ev.type == KeyPress) {
      KeySym ks = XLookupKeysym(&ev.xkey, 0);
      int alt = (ev.xkey.state & Mod1Mask) != 0;
      unsigned code = ev.xkey.keycode & 255;
      if (g->held[code] && ks != XK_bracketleft && ks != XK_bracketright) continue;
      g->held[code] = 1;
      if (ks == XK_F1) { g->hud = !g->hud; g->redraw = 1; machine_log(m, "[host] HUD %s\n", g->hud ? "on" : "off"); }
      else if (ks == XK_F2) { present_cycle_scale(m); }
      else if (ks == XK_p || ks == XK_Pause) { g->paused = !g->paused; g->redraw = 1; }
      else if (ks == XK_m || ks == XK_bracketleft || ks == XK_bracketright) sound_key(m,ks);
      else if (ks == XK_F11 || (ks == XK_Return && alt)) { present_toggle_fullscreen(m); }
      else key_event(m, ks, 1);
    }
    else if (ev.type == KeyRelease) {
      g->held[ev.xkey.keycode & 255] = 0;
      key_event(m, XLookupKeysym(&ev.xkey, 0), 0);
    }
    else if (ev.type == Expose) g->redraw = 1;
    else if (ev.type == FocusIn) g->focused = 1;
    else if (ev.type == FocusOut) {
      g->focused = 0;
      memset(g->held, 0, sizeof g->held);
      m->pad_buttons = 0;
      memset(g_rel_pending, 0, sizeof g_rel_pending);
      g_rel_n = 0;
    }
    else if (ev.type == ConfigureNotify) {
      int nw = ev.xconfigure.width, nh = ev.xconfigure.height;
      if (nw > 0 && nh > 0 && (nw != g->win_w || nh != g->win_h)) present_ensure_image(g, nw, nh);
    }
    else if (ev.type == ClientMessage && (Atom)ev.xclient.data.l[0] == g->wm_delete) machine_stop(m, 0);
    else if (ev.type == DestroyNotify) machine_stop(m, 0);
  }
}

/* ---- software HUD, blended straight into the presented frame (single XPutImage = no flicker) ---- */
static inline void hud_blend(uint32_t* buf, int bw, int bh, int x, int y, uint32_t rgb, int alpha) {
  if (x < 0 || y < 0 || x >= bw || y >= bh) return;
  uint32_t dst = buf[(size_t)y * bw + x];
  int dr = (dst >> 16) & 255, dg = (dst >> 8) & 255, db = dst & 255;
  int sr = (rgb >> 16) & 255, sg = (rgb >> 8) & 255, sb = rgb & 255;
  int r = (sr * alpha + dr * (255 - alpha)) / 255;
  int g = (sg * alpha + dg * (255 - alpha)) / 255;
  int b = (sb * alpha + db * (255 - alpha)) / 255;
  buf[(size_t)y * bw + x] = ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
}
static void hud_round_rect(uint32_t* buf, int bw, int bh, int x, int y, int w, int h, int r, uint32_t rgb, int alpha) {
  for (int j = 0; j < h; j++) {
    for (int i = 0; i < w; i++) {
      int dx = i < r ? r - i : (i >= w - r ? i - (w - r - 1) : 0);
      int dy = j < r ? r - j : (j >= h - r ? j - (h - r - 1) : 0);
      if (dx && dy && dx * dx + dy * dy > r * r) continue;
      hud_blend(buf, bw, bh, x + i, y + j, rgb, alpha);
    }
  }
}
static void hud_text(uint32_t* buf, int bw, int bh, int x, int y, int scale, uint32_t rgb, int alpha, const char* s) {
  for (; *s; s++) {
    int ch = (unsigned char)*s;
    if (ch >= 'a' && ch <= 'z') ch -= 32;
    if (ch < 32 || ch > 95) ch = '?';
    const unsigned char* glyph = kHudFont[ch - 32];
    for (int row = 0; row < 7; row++) {
      unsigned bits = glyph[row];
      for (int col = 0; col < 5; col++) {
        if (!(bits & (1u << (4 - col)))) continue;
        for (int sy = 0; sy < scale; sy++)
          for (int sx = 0; sx < scale; sx++)
            hud_blend(buf, bw, bh, x + col * scale + sx, y + row * scale + sy, rgb, alpha);
      }
    }
    x += 6 * scale;
  }
}
static void draw_hud(HostMachine* m) {
  HostGe* g = m->ge;
  if (!g || !g->xbuf || !g->img) return;
  int bw = g->win_w, bh = g->win_h;
  uint32_t* buf = g->xbuf;
  // Leave the life bar and circular minimap unobstructed.
  int scale = bw >= 3050 ? 4 : bw >= 2150 ? 3 : bw >= 1000 ? 2 : 1;
  const int box_w = 174 * scale, box_h = 26 * scale;
  const int bx = (int)(bw * .592) - box_w/2, by = 4*scale;
  char rate[64], size[64];
  snprintf(rate, sizeof rate, "%4.1f FPS   %4.1f HZ", g->draw_fps, g->field_hz);
  snprintf(size, sizeof size, "%4.1f MS   %dX %dX%d", g->draw_ms, g->scale, g->rw, g->rh);
  hud_round_rect(buf, bw, bh, bx, by, box_w, box_h, 4*scale, 0x0c191a, 216);
  hud_text(buf, bw, bh, bx+8*scale, by+4*scale, scale, 0xc0f458, 255, rate);
  hud_text(buf, bw, bh, bx+8*scale, by+15*scale, scale, 0xe2ede6, 248, size);

}

void present_frame(HostMachine* m, const uint8_t* rgba, int w, int h, int field) {
  HostGe* g = m->ge;
  (void)field;
  if (!g || !g->has_win || !rgba || w <= 0 || h <= 0) return;
  if (!g->img || !g->xbuf || g->win_w <= 0 || g->win_h <= 0) return;
  int dw = g->win_w, dh = g->win_h;
  /* aspect-preserving fit with black bars */
  double sx = (double)dw / (double)w, sy = (double)dh / (double)h;
  double s = sx < sy ? sx : sy;
  int ow = (int)(w * s + 0.5), oh = (int)(h * s + 0.5);
  if (ow > dw) ow = dw;
  if (oh > dh) oh = dh;
  int ox = (dw - ow) / 2, oy = (dh - oh) / 2;
  if (ow != dw || oh != dh) {
    for (int y = 0; y < dh; y++) memset(g->xbuf + (size_t)y * dw, 0, (size_t)dw * 4);
  }
  for (int y = 0; y < oh; y++) {
    int srcy = (int)((long long)y * h / oh);
    const uint8_t* srow = rgba + (size_t)srcy * w * 4;
    uint32_t* drow = g->xbuf + (size_t)(y + oy) * dw + ox;
    for (int x = 0; x < ow; x++) {
      int srcx = (int)((long long)x * w / ow);
      const uint8_t* p = srow + (size_t)srcx * 4;
      drow[x] = ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | (uint32_t)p[2];
    }
  }
  if (g->hud) draw_hud(m);
  int paused = g->paused || (!g->focused && m->pause_unfocused && m->fields > m->route_end);
  const char* message = paused ? (g->paused ? "PAUSED   P TO RESUME" : "PAUSED") :
                        (g_now_ms() < g->notice_until ? g->notice : NULL);
  char progress[56];
  if (!paused && m->fields < m->fast_until && m->route_n) {
    snprintf(progress, sizeof progress, "REPLAY   %u%%", (unsigned)(100.0 * m->fields / m->fast_until));
    message = progress;
  }
  if (message) {
    int scale = dw >= 600 ? 2 : 1;
    int width = ((int)strlen(message)*6+20)*scale;
    int x = (dw-width)/2, y = (dh - 24*scale)/2;
    hud_round_rect(g->xbuf, dw, dh, x, y, width, 24*scale, 4*scale, 0x0c191a, 234);
    hud_text(g->xbuf, dw, dh, x+10*scale, y+8*scale, scale, 0xc0f458, 255, message);
  }
  XPutImage(g->dpy, g->win, g->gc, g->img, 0, 0, 0, 0, (unsigned)dw, (unsigned)dh);
  XFlush(g->dpy);
}

void present_close(HostMachine* m) {
  HostGe* g = m->ge;
  if (!g || !g->has_win) return;
  if (g->img) { g->img->data = NULL; XDestroyImage(g->img); g->img = NULL; }
  or_pad_close(g->pad);
  XFreeGC(g->dpy, g->gc);
  XDestroyWindow(g->dpy, g->win);
  XCloseDisplay(g->dpy);
  g->has_win = 0;
}

/* ---- GE lifecycle ---- */
void ge_init(HostMachine* m) {
  HostGe* g = calloc(1, sizeof *g);
  m->ge = g;
  if (!g) { machine_fatal(m, "Cannot allocate GE state"); return; }
  g->next_list_id = 1;
  g->mem.user = m;
  g->mem.read = nge_read_cb;
  g->mem.write = nge_write_cb;
  g->mem.peek = nge_peek_cb;
  NgeOptions opt; memset(&opt, 0, sizeof opt);
  opt.console = 0; opt.view = 0;
  opt.patch_passthrough = 1;
#ifdef NGE_HAS_REPEAT_DISPLAY
  opt.repeat_display = !m->force_refresh;
  machine_log(m, "[ge] using EOP repeat-display detection (%s)\n", opt.repeat_display ? "on" : "off");
#endif
  opt.max_cmds_per_run = 1u << 20;
  opt.max_blob_bytes = 96u << 20;
  g->dec = nge_dec_create(&g->mem, &opt);
  if (!g->dec) { machine_fatal(m, "nge_dec_create failed"); return; }
  /* Live execution needs the GE call/return offset stack and SIGNAL semantics. */
  nge_dec_live_lists(g->dec);
  g->pool = nge_frame_pool_create(2);
  if (g->pool && nge_dec_set_frame_pool(g->dec, g->pool) != 0) {
    nge_frame_pool_destroy(g->pool);
    g->pool = NULL;
  }
  g->scale = m->scale > 0 ? m->scale : 1;
  g->eop = eop_open("psp", (unsigned)g->scale);
  if (!g->eop) { machine_fatal(m, "eop_open failed: %s", eop_last_error()); return; }
  else machine_log(m, "[eop] opened psp renderer scale %d api %u\n", g->scale, eop_api_version());
  present_init(m);
}

void ge_set_framebuf(HostMachine* m, uint32_t addr, uint32_t stride, uint32_t psm) {
  HostGe* g = m->ge;
  if (!g) return;
  g->pending_fb_addr = addr; g->pending_fb_stride = stride; g->pending_fb_psm = psm; g->pending_fb = 1;
}

static uint64_t ge_now_ns(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (uint64_t)t.tv_sec * 1000000000ull + t.tv_nsec;
}

static int compare_samples(const void* p, const void* q) {
  uint64_t a = *(const uint64_t*)p, b = *(const uint64_t*)q;
  return (a > b) - (a < b);
}

static void record_rate(HostMachine* m, HostGe* g, int drew) {
  uint64_t now = ge_now_ns();
  if (drew) {
    g->draw_fields++;
    if (g->last_draw_ns && g->draw_times < 512 && m->stats_from && m->fields > m->stats_from)
      g->draw_ns[g->draw_times++] = now - g->last_draw_ns;
    g->last_draw_ns = now;
  }
  if (!g->sample_ns || now-g->sample_ns >= 500000000ull || m->fields == m->fast_until) {
    if (g->sample_ns && now > g->sample_ns) {
      double sec = (now - g->sample_ns) * 1e-9;
      g->field_hz = (m->fields-g->sample_fields)/sec;
      g->draw_fps = (g->draw_fields-g->sample_draws)/sec;
      g->draw_ms = g->draw_fps > 0 ? 1000.0/g->draw_fps : 0;
    }
    g->sample_ns = now;
    g->sample_fields = m->fields;
    g->sample_draws = g->draw_fields;
    g->redraw = g->redraw || g->hud;
  }
  if (!m->stats_from || m->fields < m->stats_from) return;
  if (!g->stats_ns || m->fields-g->stats_fields >= 300 || m->fields == (uint64_t)m->max_frames) {
    if (g->stats_ns && now > g->stats_ns) {
      double sec = (now-g->stats_ns)*1e-9;
      uint64_t frames = g->draw_fields-g->stats_draws;
      qsort(g->draw_ns, g->draw_times, sizeof(uint64_t), compare_samples);
      double p95 = g->draw_times ? g->draw_ns[(g->draw_times*95-1)/100] * 1e-6 : 0;
      machine_log(m, "[perf] fields=%llu-%llu scale=%dx elapsed=%.4f draws=%llu draw_fps=%.2f field_hz=%.2f p95_ms=%.2f readbacks=%llu\n",
                  (unsigned long long)g->stats_fields+1, (unsigned long long)m->fields, g->scale,
                  sec, (unsigned long long)frames, frames/sec, (m->fields-g->stats_fields)/sec,
                  p95, (unsigned long long)(g->pictures-g->stats_readbacks));
    }
    g->draw_times = 0;
    g->stats_ns = now;
    g->stats_fields = m->fields;
    g->stats_draws = g->draw_fields;
    g->stats_readbacks = g->pictures;
  }
}

static void read_picture(HostMachine* m, HostGe* g) {
  unsigned w = 0, h = 0;
  // eop_read_rgba8 already waits for the submitted commands. A known-size
  // buffer lets the common path use one public call and one GPU drain.
  if (g->valid_picture &&
      eop_read_rgba8(g->eop, g->rgb, (size_t)g->rw*g->rh*4, &w, &h)) {
    if ((int)w != g->rw || (int)h != g->rh) {
      g->rw = (int)w;
      g->rh = (int)h;
      machine_log(m, "[ge] readback resized to %ux%u\n", w, h);
    }
  } else {
    if (!w || !h) {
      if (!eop_read_rgba8(g->eop, NULL, 0, &w, &h)) {
        if (!g->fb_valid && !g->valid_picture) return;
        g->timed_out++;
        machine_fatal(m, "No frame to read: %s", eop_last_error());
        return;
      }
    }
    if (!w || !h || w > 480*MAX_SCALE || h > 272*MAX_SCALE) {
      machine_fatal(m, "Unexpected renderer output %ux%u", w, h);
      return;
    }
    if (!g->rgb || g->rw != (int)w || g->rh != (int)h) {
      free(g->rgb);
      g->rgb = malloc((size_t)w*h*4);
      g->rw = (int)w;
      g->rh = (int)h;
      if (!g->rgb) { machine_fatal(m, "Out of memory for renderer readback"); return; }
      machine_log(m, "[ge] actual readback %ux%u at field %llu\n", w, h, (unsigned long long)m->fields);
    }
    if (!eop_read_rgba8(g->eop, g->rgb, (size_t)w*h*4, &w, &h)) {
      machine_fatal(m, "Readback failed: %s", eop_last_error());
      return;
    }
  }
  g->pictures++;
  g->valid_picture = g->redraw = 1;
}


/* Diagnostic (OUTRUN_VRAMDUMP=dir, OUTRUN_VRAMFIELD=n): write both 512x272 framebuffers of guest VRAM as PNGs (5551 and 5650 reads). */
static void vram_dump(HostMachine* m) {
  const char* dir = getenv("OUTRUN_VRAMDUMP"); const char* fs = getenv("OUTRUN_VRAMFIELD");
  if (!dir || !fs || m->fields != strtoull(fs, NULL, 10)) return;
  static const uint32_t bases[2] = {0x04000000u, 0x04044000u};
  for (int b = 0; b < 2; b++) for (int fmt = 0; fmt < 3; fmt++) {
    static uint8_t rgba[512 * 272 * 4];
    const uint16_t* v = (const uint16_t*)(m->fastmem + bases[b]);
    const uint32_t* v32 = (const uint32_t*)(m->fastmem + bases[b]);
    for (int i = 0; i < 512 * 272; i++) {
      uint8_t r, g, bl;
      if (fmt == 0) { uint16_t p = v[i]; r = (p & 31) * 255 / 31; g = ((p >> 5) & 31) * 255 / 31; bl = ((p >> 10) & 31) * 255 / 31; }
      else if (fmt == 1) { uint16_t p = v[i]; r = (p & 31) * 255 / 31; g = ((p >> 5) & 63) * 255 / 63; bl = ((p >> 11) & 31) * 255 / 31; }
      else { uint32_t p = v32[i % (512 * 136)]; r = p & 255; g = (p >> 8) & 255; bl = (p >> 16) & 255; }
      rgba[4*i] = r; rgba[4*i+1] = g; rgba[4*i+2] = bl; rgba[4*i+3] = 255;
    }
    char path[512]; snprintf(path, sizeof path, "%s/vram_b%d_%s_%llu.png", dir, b, fmt == 0 ? "5551" : fmt == 1 ? "5650" : "8888", (unsigned long long)m->fields);
    ge_save_png(path, rgba, 512, 272);
  }
}

void ge_vblank(HostMachine* m) {
  vram_dump(m);
  HostGe* g = m->ge;
  if (!g || !g->dec) return;
  present_pump(m);
  if (g->notice_until && g_now_ms() >= g->notice_until) {
    g->notice_until = 0;
    g->redraw = 1;
  }
  if (g->has_win && (g->paused || (!g->focused && m->pause_unfocused && m->fields > m->route_end))) {
    machine_log(m, "[host] paused field=%llu\n", (unsigned long long)m->fields);
    audio_reset_output();
    g->redraw = 1;
    while (!m->stop && (g->paused || (!g->focused && m->pause_unfocused && m->fields > m->route_end))) {
      if (g->redraw && g->rgb) present_frame(m, g->rgb, g->rw, g->rh, (int)m->fields);
      g->redraw = 0;
      struct timespec pause_delay = {0, 16000000};
      nanosleep(&pause_delay, NULL);
      present_pump(m);
    }
    g->redraw = 1;
    g->sample_ns = g->last_draw_ns = m->pace_deadline_ns = 0;
    g->stats_ns = 0;
    g->draw_times = 0;
    machine_log(m, "[host] resumed field=%llu\n", (unsigned long long)m->fields);
  }
  if (g->pad) {
    m->controller = or_pad_poll(g->pad, g->focused);
    const char* name = or_pad_name(g->pad);
    if (!!name != g->pad_connected) {
      machine_log(m, "[input] gamepad %s\n", name ? name : "disconnected");
      g->pad_connected = !!name;
    }
  }
  if (m->fields == m->fast_until && m->route_n && m->fields == m->route_end+1) {
    snprintf(g->notice, sizeof g->notice, "YOUR TURN");
    g->notice_until = g_now_ms() + 1100;
    g->redraw = 1;
    machine_log(m, "[host] live control at field %llu\n", (unsigned long long)m->fields);
  }
  input_sample(m);
  for (int i = 0; i < m->scale_count; ++i)
    if (m->scales[i].field == m->fields) present_set_scale(m, m->scales[i].scale);
  if (m->stop || !g->eop) return;
  int flipped = 0;
  if (g->pending_fb) {
    flipped = !g->fb_valid || g->pending_fb_addr != g->fb_addr ||
              g->pending_fb_stride != g->fb_stride || g->pending_fb_psm != g->fb_psm;
    g->fb_addr = g->pending_fb_addr;
    g->fb_stride = g->pending_fb_stride;
    g->fb_psm = g->pending_fb_psm;
    g->fb_valid = 1;
    g->pending_fb = 0;
  }
  if (g->fb_valid)
    nge_dec_display(g->dec, g->fb_addr & 0x0FFFFFFFu, g->fb_stride, g->fb_psm, m->fields);
  size_t bytes = 0;
  void* frame = nge_dec_seal(g->dec, 0, m->fields, g->frame_seq++, &bytes);
  if (!frame) { machine_fatal(m, "GE packet allocation failed"); return; }
  const NgeStats* st = nge_dec_stats(g->dec);
  int drew = st->draws != g->last_draws;
  // A repeated display with no new GE commands has no new GPU work.
  // Still drain every decoder packet, process input and respect PSP timing.
#ifdef NGE_HAS_REPEAT_DISPLAY
  int repeat = (((const NimbusGeFrameHeader*)frame)->flags & NGE_FRAME_REPEAT) != 0;
#else
  // Compatibility with Eye of Providence v0.1.0.
  int repeat = st->cmds == g->last_cmds;
#endif
  if (g->valid_picture && !m->force_refresh && !flipped && repeat) {
    g->display_repeats++;
  } else if (eop_submit(g->eop, frame, bytes)) {
    g->submitted++;
    read_picture(m, g);
  } else {
    g->refused++;
    if (g->refused <= 5) machine_log(m, "[ge] submission rejected: %s\n", eop_last_error());
  }
  nge_frame_pool_release(g->pool, frame);
  g->last_draws = st->draws;
  g->last_cmds = st->cmds;
  record_rate(m, g, drew);
  if (!g->valid_picture) return;
  if (g->redraw && (m->fields >= m->fast_until || !m->route_n || (g->pictures % 8) == 0)) {
    present_frame(m, g->rgb, g->rw, g->rh, (int)m->fields);
    g->redraw = 0;
  }
  if (m->shot_dir) {
    for (int k = 0; k < m->shot_n; ++k) {
      if (!m->shot_taken[k] && m->shot_frames[k] == m->fields) {
        char path[1024];
        snprintf(path, sizeof path, "%s/frame_%06llu.png", m->shot_dir, (unsigned long long)m->fields);
        ge_save_png(path, g->rgb, g->rw, g->rh);
        m->shot_taken[k] = 1;
        machine_log(m, "[shot] %s (%dx%d)\n", path, g->rw, g->rh);
      }
    }
  }
}

static void ge_dispatch_events(HostMachine* m, HostGeList* L) {
  HostGe* g = m->ge;
  NgeEvent evs[64];
  size_t n;
  while ((n = nge_dec_drain_events(g->dec, evs, 64)) > 0) {
    for (size_t i = 0; i < n; i++) {
      uint32_t kind = evs[i].kind;
      if (kind != NGE_SIGNAL && kind != NGE_FINISH) continue;
      if (!(m->ge_cbid != 0xffffffffu && L->cbid == m->ge_cbid)) continue;
      uint32_t func = (kind == NGE_FINISH) ? m->ge_finish_entry : m->ge_signal_entry;
      uint32_t arg = (kind == NGE_FINISH) ? m->ge_finish_arg : m->ge_signal_arg;
      if (func && m->current)
        hle_run_guest_nested(&m->current->ctx, func, NIMBUS_PSP_PC_CALLBACK_RETURN,
                             evs[i].ev.arg & 0xFFFFFFu, arg, (evs[i].ev.cmd_addr + 4u) & 0x0FFFFFFFu, 0);
    }
  }
}


/* Diagnostic (OUTRUN_GE_SCAN=1): log texture state at every PRIM of a list. Linear walk with JUMP/CALL/RET. */
static void ge_scan_list(HostMachine* m, uint32_t start, uint32_t stall) {
  static int on = -1; if (on < 0) on = getenv("OUTRUN_GE_SCAN") != NULL;
  if (!on) return;
  { const char* ff = getenv("OUTRUN_SCAN_FIELD"); if (ff && m->fields != strtoull(ff, NULL, 10)) return; }
  uint32_t reg[256] = {0}, base = 0, pc = start & 0x0fffffffu, ret[16]; int sp = 0, n = 0;
  for (int steps = 0; steps < 400000; steps++) {
    if (!sp && stall && pc == (stall & 0x0fffffffu)) break;
    const uint32_t* w = nge_peek_cb(m, pc, 4); if (!w) break;
    uint32_t c = *w >> 24, a = *w & 0xffffff; reg[c] = a;
    if (c == 0x10) base = (a << 8) & 0x0f000000u;
    else if (c == 0x08) { pc = (base | a) & 0x0ffffffcu; continue; }
    else if (c == 0x0a) { if (sp < 16) ret[sp++] = pc + 4; pc = (base | a) & 0x0ffffffcu; continue; }
    else if (c == 0x0b) { if (!sp) break; pc = ret[--sp]; continue; }
    else if (c == 0x0c || c == 0x0f) { if (c == 0x0c) break; }
    else if (c == 0x04 && n < 4000) {
      n++;
      { const char* dd = getenv("OUTRUN_TEXDUMP"); static uint32_t seen[64]; static int ns;
        uint32_t tbp = (reg[0xa0] | ((reg[0xa8] & 0xff0000) << 8)) & 0x0fffffffu; int psm = reg[0xc3] & 0xf;
        int tw = 1 << (reg[0xb8] & 15), th = 1 << ((reg[0xb8] >> 8) & 15);
        if (dd && ns < 64 && (psm == 8 || psm == 4)) { int dup = 0; for (int i = 0; i < ns; i++) dup |= seen[i] == tbp;
          size_t nb = psm == 8 ? (size_t)tw * th / 2 : (size_t)(reg[0xa8] & 0xffff) * th / 2;
          if (!dup && nge_peek_cb(m, tbp, (uint32_t)nb)) { seen[ns++] = tbp; char path[512]; FILE* f;
            snprintf(path, sizeof path, "%s/raw_psm%d_%08x_%dx%d_bw%x_mode%x.bin", dd, psm, tbp, tw, th, reg[0xa8] & 0xffff, reg[0xc2] & 1);
            if ((f = fopen(path, "wb"))) { fwrite(nge_peek_cb(m, tbp, (uint32_t)nb), 1, nb, f); fclose(f); }
            if (psm == 4) { uint32_t cb = (reg[0xb0] | ((reg[0xb1] & 0xff0000) << 8)) & 0x0fffffffu; snprintf(path, sizeof path, "%s/clut_%08x_mode%06x.bin", dd, cb, reg[0xc5]);
              if (nge_peek_cb(m, cb, 1024) && (f = fopen(path, "wb"))) { fwrite(nge_peek_cb(m, cb, 1024), 1, 1024, f); fclose(f); } } } }
        if (dd && ns < 64 && psm == 3 && !(reg[0xc2] & 1)) { int dup = 0; for (int i = 0; i < ns; i++) dup |= seen[i] == tbp;
          const uint8_t* px = nge_peek_cb(m, tbp, (uint32_t)tw * th * 4);
          if (!dup && px) { seen[ns++] = tbp; char path[512]; snprintf(path, sizeof path, "%s/tex_%03d_%08x_%dx%d.png", dd, ns, tbp, tw, th); ge_save_png(path, px, tw, th); } } }
      if (getenv("OUTRUN_GE_SCAN2") && (reg[0x9d] & 0xffff) == 0x200) machine_log(m, "[gescan2] field=%llu prim=%06x tme=%x tpsm=%x tsize0=%06x tbp0=%06x tbw0=%06x clutmode=%06x vtype=%06x fbp=%06x fbw=%06x zbp=%06x blend=%x alphatest=%x scissor=%06x/%06x region=%06x/%06x tfunc=%06x\n", (unsigned long long)m->fields, a, reg[0x1e]&1, reg[0xc3]&0xf, reg[0xb8], reg[0xa0], reg[0xa8], reg[0xc5], reg[0x12], reg[0x9c], reg[0x9d], reg[0x9e], reg[0x21]&1, reg[0x22]&1, reg[0xd4], reg[0xd5], reg[0x15], reg[0x16], reg[0xc9]);
      if (getenv("OUTRUN_SCAN_MAINREGS") && (reg[0x9d] & 0xffff) == 0x200) { static int mc; if (mc++ < 8) {
        char b[4096]; int o = 0; for (int r = 0; r < 256; r++) if (reg[r] && o < 4000) o += snprintf(b + o, sizeof b - o, "%02x=%06x ", r, reg[r] & 0xffffff);
        machine_log(m, "[scanmain] prim=%06x %s\n", a, b); } }
      if (getenv("OUTRUN_SCAN_REGS") && n <= 3) {
        char b[4096]; int o = 0; for (int r = 0; r < 256; r++) if (reg[r] && o < 4000) o += snprintf(b + o, sizeof b - o, "%02x=%06x ", r, reg[r] & 0xffffff);
        machine_log(m, "[scanr] prim=%06x %s\n", a, b);
      }
      if (getenv("OUTRUN_SCAN_VERTS") && n <= 3) {
        uint32_t va = ((reg[0x01] & 0xffffff) | ((reg[0x10] & 0x0f0000) << 8)) & 0x0fffffffu; const uint32_t* vw = nge_peek_cb(m, va, 64);
        if (vw) machine_log(m, "[scanv] prim=%06x vtype=%06x vaddr=%08x: %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x\n", a, reg[0x12], va, vw[0], vw[1], vw[2], vw[3], vw[4], vw[5], vw[6], vw[7], vw[8], vw[9], vw[10], vw[11]);
      }
      machine_log(m, "[gescan] field=%llu prim=%06x tpsm=%x tmode=%06x tsize0=%06x tbp0=%06x tbw0=%06x cmode=%06x cbp=%06x/%06x tflt=%06x tmap=%06x vtype=%06x fbp=%06x/%06x fpsm=%x\n",
        (unsigned long long)m->fields, a, reg[0xc3] & 0xf, reg[0xc2], reg[0xb8], reg[0xa0], reg[0xa8], reg[0xc5], reg[0xb0], reg[0xb1], reg[0xc6], reg[0xc0], reg[0x12], reg[0x9c], reg[0x9d], reg[0xd2] & 3);
    }
    pc += 4;
  }
}

static void ge_run_list(HostMachine* m, HostGeList* L) {
  HostGe* g = m->ge;
  if (!L->used) return;
  ge_scan_list(m, L->list.start, L->list.stall);
  L->state = 1; // QUEUED
  L->state = 2; // DRAWING_DONE
  NgeRunResult r = nge_dec_run(g->dec, &L->list);
  ge_dispatch_events(m, L);
  int guard = 0;
  while (r == NGE_RUN_PAUSED && guard++ < 64) { r = nge_list_resume(g->dec, &L->list); ge_dispatch_events(m, L); }
  if (r == NGE_RUN_STALLED) {
    L->state = 3; // STALL_REACHED
  } else if (r == NGE_RUN_DONE) {
    L->state = 0; // DONE
  } else {
    NgeDecState state;
    nge_dec_save_state(g->dec, &state);
    machine_fatal(m, "GE list %x failed (%d), start=%08x pc=%08x base=%08x offset=%08x depth=%d",
                  L->id,(int)r,L->list.start,L->list.pc,state.reg[16],state.offset_addr,L->list.depth);
    L->state = 0;
  }
}

int ge_list_enqueue(HostMachine* m, uint32_t list_addr, uint32_t stall_addr, uint32_t cbid) {
  HostGe* g = m->ge;
  if (!g) return -1;
  int slot = -1;
  for (int i = 0; i < HOST_MAX_LISTS; i++) if (!g->lists[i].used) { slot = i; break; }
  if (slot < 0) {
    static uint32_t recycle_cursor = 0;
    for (int k = 0; k < HOST_MAX_LISTS; k++) {
      uint32_t i = (recycle_cursor + (uint32_t)k) % HOST_MAX_LISTS;
      if (g->lists[i].used && g->lists[i].state == 0) { slot = (int)i; recycle_cursor = i + 1; break; }
    }
  }
  if (slot < 0) return -1;
  HostGeList* L = &g->lists[slot];
  memset(L, 0, sizeof *L);
  L->used = 1;
  L->id = g->next_list_id++;
  L->cbid = cbid;
  L->state = 1;
  nge_list_init(&L->list, L->id, list_addr, stall_addr);
  L->list.cbid = cbid;
  ge_run_list(m, L);
  return (int)L->id;
}

int ge_list_update_stall(HostMachine* m, uint32_t id, uint32_t new_stall) {
  HostGe* g = m->ge;
  if (!g) return -1;
  for (int i = 0; i < HOST_MAX_LISTS; i++) {
    HostGeList* L = &g->lists[i];
    if (L->used && L->id == id) {
      nge_list_set_stall(&L->list, new_stall);
      if (L->state == 3 || L->state == 4) ge_run_list(m, L);
      return 0;
    }
  }
  return -1;
}

void ge_continue(HostMachine* m) {
  HostGe* g = m->ge;
  if (!g) return;
  for (int i = 0; i < HOST_MAX_LISTS; i++) {
    HostGeList* L = &g->lists[i];
    if (L->used && L->state == 4) ge_run_list(m, L);
  }
}

void ge_drawsync(HostMachine* m) { (void)m; }

int ge_list_sync(HostMachine* m, uint32_t id, uint32_t type) {
  HostGe* g = m->ge;
  (void)type;
  if (!g) return 0;
  for (int i = 0; i < HOST_MAX_LISTS; i++) {
    HostGeList* L = &g->lists[i];
    if (L->used && L->id == id) return L->state;
  }
  if (id == 0xffffffffu) return 0;
  return 0;
}

void ge_stats(HostMachine* m, uint64_t* pictures, uint64_t* submitted, uint64_t* refused) {
  HostGe* g = m->ge;
  *pictures = g ? g->pictures : 0; *submitted = g ? g->submitted : 0; *refused = g ? g->refused : 0;
  if (g && g->dec) {
    const NgeStats* st = nge_dec_stats(g->dec);
    machine_log(m, "[ge] draw_fields=%llu repeats=%llu timeouts=%llu\n",
        (unsigned long long)g->draw_fields, (unsigned long long)g->display_repeats, (unsigned long long)g->timed_out);
    machine_log(m, "[ge] decoder: cmds=%llu lists=%llu frames=%llu draws=%llu clears=%llu transfers=%llu textures=%llu targets=%llu unsupported=%llu mem_faults=%llu list_errors=%llu\n",
      (unsigned long long)st->cmds, (unsigned long long)st->lists, (unsigned long long)st->frames, (unsigned long long)st->draws,
      (unsigned long long)st->clears, (unsigned long long)st->transfers, (unsigned long long)st->textures, (unsigned long long)st->targets,
      (unsigned long long)st->unsupported, (unsigned long long)st->mem_faults, (unsigned long long)st->list_errors);
  }
}

void ge_shutdown(HostMachine* m) {
  HostGe* g = m->ge;
  if (!g) return;
  present_close(m);
  if (g->eop) eop_close(g->eop);
  if (g->dec) nge_dec_destroy(g->dec);
  if (g->pool) nge_frame_pool_destroy(g->pool);
  free(g->rgb);
  free(g->xbuf);
  free(g);
  m->ge = NULL;
}

/* ---- audio timing hooks (state lives in host/audio.c) ---- */
int ge_audio_alloc_channel(HostMachine* m) { return audio_ch_alloc(m); }
void ge_audio_reserve(HostMachine* m, int ch, int samples, int format) { audio_ch_reserve(m, ch, samples, format); }
void ge_audio_release(HostMachine* m, int ch) { audio_ch_release(m, ch); }
void ge_audio_set_len(HostMachine* m, int ch, int samples) { audio_ch_set_len(m, ch, samples); }
int ge_audio_samples(HostMachine* m, int ch) { return audio_ch_samples(m, ch); }
uint64_t ge_audio_delay_us(HostMachine* m, int ch) { return audio_ch_delay_us(m, ch); }

// The Mali's dma-buf import, pretended with Mesa: the memory is turned into an ordinary picture whenever it is drawn.
// Also: pictures of the screen, and button presses. NOIMAGE=n: the import is refused from the nth on. NOTEX=n: no texture for
// the nth. DIRTY=1: complains when Kino leaves GL's settings changed for SDL.
#define _GNU_SOURCE
#include <errno.h>
#include <SDL2/SDL.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
typedef struct { int w, h, fd, s, vo, uo, m709, full; GLuint t2d, ext; void *img; unsigned char *map; size_t size; } Im;
static Im im[64]; static int nim, live, shots; static Im *latest;
static void *real(const char *n) { static void *e, *g; if (!e) e = dlopen("libEGL.so.1", RTLD_NOW); if (!g) g = dlopen("libGLESv2.so.2", RTLD_NOW); void *p = dlsym(g, n); if (!p) p = dlsym(e, n); if (!p) p = (void *)((__typeof__(eglGetProcAddress) *)dlsym(e, "eglGetProcAddress"))(n); return p; }
#define R(n) ((__typeof__(n) *)real(#n))
const char *eglQueryString(EGLDisplay d, EGLint n) { static char b[8000]; const char *s = R(eglQueryString)(d, n); if (n != EGL_EXTENSIONS || !d) return s; snprintf(b, sizeof b, "%s EGL_EXT_image_dma_buf_import ", s); return b; }
static int c8(float v) { return v < 0 ? 0 : v > 255 ? 255 : (int)(v + .5f); }
static void fill(Im *m) {
  static unsigned char *px; static int cap; if (cap < m->w * m->h * 4) px = realloc(px, cap = m->w * m->h * 4);
  float kr = m->m709 ? .2126f : .299f, kb = m->m709 ? .0722f : .114f, kg = 1 - kr - kb;
  for (int y = 0; y < m->h; y++) for (int x = 0; x < m->w; x++) { float Y = (m->map[y * m->s + x] - 16) * 255 / 219.f, U = (m->map[m->uo + y / 2 * (m->s / 2) + x / 2] - 128) * 255 / 224.f, V = (m->map[m->vo + y / 2 * (m->s / 2) + x / 2] - 128) * 255 / 224.f;
    unsigned char *p = px + (y * m->w + x) * 4; p[0] = c8(Y + 2 * (1 - kr) * V); p[2] = c8(Y + 2 * (1 - kb) * U); p[1] = c8(Y - 2 * (1 - kb) * kb / kg * U - 2 * (1 - kr) * kr / kg * V); p[3] = 255; }
  GLint was; R(glGetIntegerv)(GL_TEXTURE_BINDING_2D, &was); R(glBindTexture)(GL_TEXTURE_2D, m->t2d); R(glTexSubImage2D)(GL_TEXTURE_2D, 0, 0, 0, m->w, m->h, GL_RGBA, GL_UNSIGNED_BYTE, px); R(glBindTexture)(GL_TEXTURE_2D, was);
}
EGLImageKHR eglCreateImageKHR(EGLDisplay d, EGLContext c, EGLenum t, EGLClientBuffer b, const EGLint *a) {
  if (t != EGL_LINUX_DMA_BUF_EXT) return R(eglCreateImageKHR)(d, c, t, b, a);
  static int asked; const char *no = getenv("NOIMAGE"); if (++asked, no && asked >= atoi(no)) { puts("SIM: import refused"); fflush(stdout); return NULL; }
  Im *m = NULL; for (int i = 0; i < 64 && !m; i++) if (!im[i].w) m = &im[i]; if (!m) { puts("SIM BUG: images never destroyed"); return NULL; }
  for (; *a != EGL_NONE; a += 2) switch (a[0]) { case EGL_WIDTH: m->w = a[1]; break; case EGL_HEIGHT: m->h = a[1]; break; case EGL_DMA_BUF_PLANE0_FD_EXT: m->fd = a[1]; break; case EGL_DMA_BUF_PLANE0_PITCH_EXT: m->s = a[1]; break;
    case EGL_DMA_BUF_PLANE1_OFFSET_EXT: m->vo = a[1]; break; case EGL_DMA_BUF_PLANE2_OFFSET_EXT: m->uo = a[1]; break; case EGL_YUV_COLOR_SPACE_HINT_EXT: m->m709 = a[1] == EGL_ITU_REC709_EXT; break; }
  if (m->s % 32) { printf("SIM: stride %d refused\n", m->s); m->w = 0; return NULL; }
  struct stat st; fstat(m->fd, &st); m->size = st.st_size; m->map = mmap(NULL, m->size, PROT_READ, MAP_SHARED, m->fd, 0); if (m->map == MAP_FAILED) { puts("SIM BUG: not a shared picture"); return NULL; }
  GLint was; R(glGetIntegerv)(GL_TEXTURE_BINDING_2D, &was); R(glGenTextures)(1, &m->t2d); R(glBindTexture)(GL_TEXTURE_2D, m->t2d); R(glTexImage2D)(GL_TEXTURE_2D, 0, GL_RGBA, m->w, m->h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
  R(glTexParameteri)(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR); R(glBindTexture)(GL_TEXTURE_2D, was);
  m->img = R(eglCreateImageKHR)(d, R(eglGetCurrentContext)(), EGL_GL_TEXTURE_2D_KHR, (EGLClientBuffer)(uintptr_t)m->t2d, (EGLint[]){ EGL_NONE });
  if (!m->img) puts("SIM: Mesa refused the image"); latest = m; nim++; live++; return m->img; }
EGLBoolean eglDestroyImageKHR(EGLDisplay d, EGLImageKHR i) { for (int k = 0; k < 64; k++) if (im[k].w && im[k].img == i) { munmap(im[k].map, im[k].size); R(glDeleteTextures)(1, &im[k].t2d); im[k].w = 0; live--; } return R(eglDestroyImageKHR)(d, i); }
static GLuint extnow;
void glBindTexture(GLenum t, GLuint x) { R(glBindTexture)(t, x); if (t == 0x8D65) { extnow = x; for (int k = 0; k < 64; k++) if (im[k].w && im[k].ext == x && x) fill(&im[k]); } }
void glEGLImageTargetTexture2DOES(GLenum t, void *i) { static int n; const char *no = getenv("NOTEX"); if (++n, no && n == atoi(no)) { puts("SIM: texture refused"); fflush(stdout); R(glEnable)(0xdead); return; } if (latest && latest->img == i) latest->ext = extnow; ((void (*)(GLenum, void *))real("glEGLImageTargetTexture2DOES"))(t, i); }
static SDL_Renderer *rr; static int want; static char wantname[100]; static long presents;
void SDL_RenderPresent(SDL_Renderer *r) { static void (*p)(SDL_Renderer *); if (!p) p = dlsym(RTLD_NEXT, "SDL_RenderPresent"); rr = r; presents++;
  if (want) { int w, h; SDL_GetRendererOutputSize(r, &w, &h); SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, w, h, 24, SDL_PIXELFORMAT_RGB24); SDL_Rect v; SDL_RenderGetViewport(r, &v); int lw, lh; SDL_RenderGetLogicalSize(r, &lw, &lh); SDL_RenderSetLogicalSize(r, 0, 0); SDL_RenderReadPixels(r, NULL, SDL_PIXELFORMAT_RGB24, s->pixels, s->pitch); SDL_RenderSetLogicalSize(r, lw, lh); SDL_SaveBMP(s, wantname); SDL_FreeSurface(s); printf("SIM shot %s, GL error %x\n", wantname, R(glGetError)()); fflush(stdout); want = 0; shots++; }
  p(r); }
// PRESS="3:1 5:s=name 7:q": at 3 s button 1, at 5 s a picture, at 7 s the end (tenths allowed)
static void *press(void *u) { (void)u; char b[600]; snprintf(b, sizeof b, "%s", getenv("PRESS")); double t = 0; char *sv;
  for (char *p = strtok_r(b, " ", &sv); p; p = strtok_r(NULL, " ", &sv)) { char *c = strchr(p, ':') + 1; double at = atof(p); if (at > t) usleep((at - t) * 1e6); t = at > t ? at : t;
    if (*c == 's') { snprintf(wantname, sizeof wantname, "%s/%s.bmp", getenv("OUT"), c + 2); want = 1; } else if (*c == 'q') { printf("SIM end: %ld presents, %d images made, %d live\n", presents, nim, live); fflush(stdout); _exit(0); }
    else { SDL_Event e; memset(&e, 0, sizeof e); int k = atoi(c); e.type = SDL_CONTROLLERBUTTONDOWN; e.cbutton.button = k; e.cbutton.state = 1; SDL_PushEvent(&e); int ms = strchr(c, '+') ? atoi(strchr(c, '+') + 1) : 50; usleep(ms * 500);
      if (strchr(c, 'l')) { int f = open("/dev/shm/SharedSettings", O_RDWR), x = 0; pread(f, &x, 4, 4); x--; pwrite(f, &x, 4, 4); close(f); }
      usleep(ms * 500); t += ms / 1000.; e.type = SDL_CONTROLLERBUTTONUP; e.cbutton.state = 0; SDL_PushEvent(&e); } }
  return NULL; }
__attribute__((constructor)) static void go(void) { if (getenv("PRESS") && !strcmp(program_invocation_short_name, "kino")) { pthread_t t; pthread_create(&t, NULL, press, NULL); } }
// GL's settings before and after Kino's own drawing (glViewport is its first change, SDL_RenderFlush comes before)
static GLint seen[12]; static void state(GLint *v) { static const GLenum n[] = { GL_CURRENT_PROGRAM, GL_ARRAY_BUFFER_BINDING, GL_ACTIVE_TEXTURE, 0x8D67, GL_TEXTURE_BINDING_2D, GL_FRAMEBUFFER_BINDING, GL_BLEND, GL_SCISSOR_TEST };
  for (int i = 0; i < 8; i++) R(glGetIntegerv)(n[i], &v[i]); R(glGetIntegerv)(GL_VIEWPORT, v + 8); }
static int in_kino; int SDL_RenderFlush(SDL_Renderer *r) { static int (*f)(SDL_Renderer *); if (!f) f = dlsym(RTLD_NEXT, "SDL_RenderFlush"); int x = f(r); if (getenv("DIRTY")) { state(seen); in_kino = 1; } return x; }
int SDL_RenderCopyF(SDL_Renderer *r, SDL_Texture *t, const SDL_Rect *a, const SDL_FRect *b) { static int (*f)(SDL_Renderer *, SDL_Texture *, const SDL_Rect *, const SDL_FRect *); if (!f) f = dlsym(RTLD_NEXT, "SDL_RenderCopyF");
  if (in_kino) { static int told, ok; GLint now[12]; state(now); in_kino = 0; if (memcmp(now, seen, sizeof now)) { if (told++ < 3) puts("SIM BUG: GL settings left changed"); } else if (!ok++) puts("SIM: GL settings as they were"); fflush(stdout); } return f(r, t, a, b); }

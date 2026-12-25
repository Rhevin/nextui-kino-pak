// The video engine's picture drawn by the GPU from where it lies: no copy, no upload. For SDL's OpenGL ES renderer with
// EGL_EXT_image_dma_buf_import (the H700's Mali). Our few GL calls go between SDL's, so everything SDL has set is put back.
#define _GNU_SOURCE
#include "kino.h"
#include <SDL2/SDL_opengles2.h>
#include <dlfcn.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

extern atomic_int cedar_direct;                          // src/cedar/cedardec.c
int cedar_dmabuf(const void *y, unsigned *serial, unsigned *id);

#define GL_FUNCS(X) X(void, glUseProgram, (GLuint)) X(GLuint, glCreateShader, (GLenum)) \
  X(void, glShaderSource, (GLuint, GLsizei, const GLchar *const *, const GLint *)) X(void, glCompileShader, (GLuint)) X(void, glDeleteShader, (GLuint)) X(void, glDeleteProgram, (GLuint)) \
  X(void, glGetProgramiv, (GLuint, GLenum, GLint *)) X(GLuint, glCreateProgram, (void)) X(void, glAttachShader, (GLuint, GLuint)) \
  X(void, glLinkProgram, (GLuint)) X(void, glBindAttribLocation, (GLuint, GLuint, const GLchar *)) \
  X(void, glVertexAttribPointer, (GLuint, GLint, GLenum, GLboolean, GLsizei, const void *)) X(void, glEnableVertexAttribArray, (GLuint)) \
  X(void, glDisableVertexAttribArray, (GLuint)) X(void, glGetVertexAttribiv, (GLuint, GLenum, GLint *)) \
  X(void, glGetVertexAttribPointerv, (GLuint, GLenum, void **)) X(void, glDrawArrays, (GLenum, GLint, GLsizei)) \
  X(void, glGenTextures, (GLsizei, GLuint *)) X(void, glDeleteTextures, (GLsizei, const GLuint *)) X(void, glBindTexture, (GLenum, GLuint)) \
  X(void, glTexParameteri, (GLenum, GLenum, GLint)) X(void, glViewport, (GLint, GLint, GLsizei, GLsizei)) X(void, glGetIntegerv, (GLenum, GLint *)) \
  X(const GLubyte *, glGetString, (GLenum)) X(GLenum, glGetError, (void)) X(void, glEnable, (GLenum)) X(void, glDisable, (GLenum)) \
  X(GLboolean, glIsEnabled, (GLenum)) X(void, glBindBuffer, (GLenum, GLuint)) X(void, glActiveTexture, (GLenum))
#define X(r, n, a) static r (*k_##n) a;
GL_FUNCS(X)
#undef X
#define EXT_TEX 0x8D65   // GL_TEXTURE_EXTERNAL_OES
static void *dpy, *(*create_image)(void *, void *, unsigned, void *, const int *);
static unsigned (*destroy_image)(void *, void *);
static void (*image_target)(GLenum, void *);
static SDL_Renderer *ren;
static GLuint prog;
static struct { int fd, w, h, matrix, full; unsigned serial, id; GLuint tex; void *img; } made[40];   // the engine has up to 15 more than the film refers back to (16)
static int nmade;

static int has(const char *list, const char *word) {
  size_t n = strlen(word);
  for (const char *p = list; p && (p = strstr(p, word)); p += n) if ((p == list || p[-1] == ' ') && (!p[n] || p[n] == ' ')) return 1;
  return 0;
}
static void *sym(const char *n) {
  static void *egl;
  if (!egl) egl = dlopen("libEGL.so.1", RTLD_NOW);
  if (!egl) egl = dlopen("libEGL.so", RTLD_NOW);
  void *p = dlsym(RTLD_DEFAULT, n);
  if (!p && egl) p = dlsym(egl, n);
  return p ? p : SDL_GL_GetProcAddress(n);
}

static int setup(void) {
  SDL_RendererInfo ri;
  if (SDL_GetRendererInfo(ren, &ri) != 0 || strcmp(ri.name, "opengles2")) return 0;
  #define X(r, n, a) if (!(*(void **)&k_##n = sym(#n))) return 0;
  GL_FUNCS(X)
  #undef X
  void *(*display)(void); const char *(*query)(void *, int);
  *(void **)&display = sym("eglGetCurrentDisplay"); *(void **)&query = sym("eglQueryString");
  if (!display || !query || !(dpy = display()) || !has(query(dpy, 0x3055), "EGL_EXT_image_dma_buf_import") ||
      !has((const char *)k_glGetString(GL_EXTENSIONS), "GL_OES_EGL_image_external")) return 0;
  *(void **)&create_image = sym("eglCreateImageKHR"); *(void **)&destroy_image = sym("eglDestroyImageKHR");
  *(void **)&image_target = sym("glEGLImageTargetTexture2DOES");
  if (!create_image || !destroy_image || !image_target) return 0;
  const char *src[2] = { "attribute vec4 p; varying vec2 t; void main(){ gl_Position=vec4(p.xy,0.,1.); t=p.zw; }",
    "#extension GL_OES_EGL_image_external : require\nprecision mediump float; varying vec2 t; uniform samplerExternalOES s; void main(){ gl_FragColor=vec4(texture2D(s,t).rgb,1.); }" };
  prog = k_glCreateProgram();
  for (int i = 0; i < 2; i++) {
    GLuint s = k_glCreateShader(i ? GL_FRAGMENT_SHADER : GL_VERTEX_SHADER);
    k_glShaderSource(s, 1, &src[i], NULL); k_glCompileShader(s); k_glAttachShader(prog, s); k_glDeleteShader(s);   // goes with the program
  }
  k_glBindAttribLocation(prog, 0, "p"); k_glLinkProgram(prog);
  GLint ok = 0; k_glGetProgramiv(prog, GL_LINK_STATUS, &ok);
  if (!ok) { k_glDeleteProgram(prog); prog = 0; }
  return ok;
}
void gpu_init(SDL_Renderer *r) {
  ren = r;
  const char *off = getenv("KINO_DIRECT");   // KINO_DIRECT=0: copy the pictures, to compare
  int on = !(off && *off == '0') && setup();
  atomic_store(&cedar_direct, on);
  fprintf(stderr, "pictures straight to the GPU: %s\n", on ? "yes" : "no");
}

int gpu_direct(void) { return atomic_load(&cedar_direct); }

// Lets go of the engine's memory. A picture still being drawn is safe: GL keeps what its commands use until they are done.
void gpu_forget(void) {
  for (int i = 0; i < nmade; i++) { k_glDeleteTextures(1, &made[i].tex); if (made[i].img) destroy_image(dpy, made[i].img); }
  nmade = 0;
}
// The texture over a picture; made once for each of the decoder's buffers. 0: the GPU doesn't take it.
static GLuint texture_of(const KinoDirect *p, int bt709, int full) {
  unsigned serial, id; int fd = cedar_dmabuf(p->data[0], &serial, &id);
  if (fd < 0) return 0;
  if (nmade && (made[0].serial != serial || made[0].w != p->w || made[0].h != p->h || made[0].matrix != bt709 || made[0].full != full)) gpu_forget();
  for (int i = 0; i < nmade; i++) if (made[i].fd == fd && made[i].id == id) return made[i].tex;
  if (nmade == sizeof made / sizeof *made) gpu_forget();
  int at[] = { 0x3057, p->w, 0x3056, p->h, 0x3271, 0x32315659 /* YV12 */, 0x3272, fd, 0x3273, 0, 0x3274, p->stride[0],
               0x3275, fd, 0x3276, (int)(p->data[2] - p->data[0]), 0x3277, p->stride[2], 0x3278, fd, 0x3279, (int)(p->data[1] - p->data[0]), 0x327A, p->stride[1],
               0x327B, bt709 ? 0x3280 : 0x327F, 0x327C, full ? 0x3282 : 0x3283, 0x3038 };
  void *img = create_image(dpy, NULL, 0x3270, NULL, at);
  if (!img) return 0;
  while (k_glGetError()) {}
  GLuint t = 0; k_glGenTextures(1, &t);
  k_glBindTexture(EXT_TEX, t); image_target(EXT_TEX, img);
  k_glTexParameteri(EXT_TEX, GL_TEXTURE_MIN_FILTER, GL_LINEAR); k_glTexParameteri(EXT_TEX, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  k_glTexParameteri(EXT_TEX, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE); k_glTexParameteri(EXT_TEX, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  if (!t || k_glGetError()) { k_glDeleteTextures(1, &t); destroy_image(dpy, img); return 0; }   // not kept: it would be drawn as good
  made[nmade].fd = fd; made[nmade].id = id; made[nmade].w = p->w; made[nmade].h = p->h; made[nmade].matrix = bt709; made[nmade].full = full;
  made[nmade].serial = serial; made[nmade].tex = t; made[nmade].img = img; nmade++;
  return t;
}

int gpu_takes(const KinoDirect *p, int bt709, int full) {
  SDL_RenderFlush(ren);
  GLint unit, was; k_glGetIntegerv(GL_ACTIVE_TEXTURE, &unit); k_glGetIntegerv(0x8D67 /* external binding */, &was);
  int ok = texture_of(p, bt709, full) != 0;
  k_glBindTexture(EXT_TEX, was);
  if (!ok && cedar_dmabuf(p->data[0], &(unsigned){ 0 }, &(unsigned){ 0 }) >= 0) {   // it is the engine's, and the GPU refused: don't try again
    fprintf(stderr, "the GPU doesn't take the picture (%dx%d, stride %d): copied from here\n", p->w, p->h, p->stride[0]);
    atomic_store(&cedar_direct, 0); gpu_forget();
  }
  return ok;
}

// src in picture pixels, dst in Kino's layout (SDL's logical size).
void gpu_draw(const KinoDirect *p, int bt709, int full, const SDL_Rect *src, const SDL_Rect *dst) {
  int ow, oh; float sx, sy; SDL_Rect vp;
  SDL_RenderFlush(ren);
  SDL_GetRendererOutputSize(ren, &ow, &oh); SDL_RenderGetScale(ren, &sx, &sy); SDL_RenderGetViewport(ren, &vp);
  float x0 = (vp.x + dst->x) * sx / ow * 2 - 1, x1 = (vp.x + dst->x + dst->w) * sx / ow * 2 - 1;
  float y0 = 1 - (vp.y + dst->y) * sy / oh * 2, y1 = 1 - (vp.y + dst->y + dst->h) * sy / oh * 2;
  float u0 = (float)src->x / p->w, u1 = (float)(src->x + src->w) / p->w, v0 = (float)src->y / p->h, v1 = (float)(src->y + src->h) / p->h;
  const float quad[16] = { x0, y0, u0, v0, x1, y0, u1, v0, x0, y1, u0, v1, x1, y1, u1, v1 };

  GLint was_prog, was_buf, was_unit, was_ext, was_vp[4], on[4], abuf, asize, atype, anorm, astride; void *aptr;
  GLboolean blend = k_glIsEnabled(GL_BLEND), scissor = k_glIsEnabled(GL_SCISSOR_TEST);
  k_glGetIntegerv(GL_CURRENT_PROGRAM, &was_prog); k_glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &was_buf);
  k_glGetIntegerv(GL_ACTIVE_TEXTURE, &was_unit); k_glGetIntegerv(GL_VIEWPORT, was_vp);
  for (int i = 0; i < 4; i++) k_glGetVertexAttribiv(i, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &on[i]);
  k_glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING, &abuf); k_glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_SIZE, &asize);
  k_glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_TYPE, &atype); k_glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_NORMALIZED, &anorm);
  k_glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_STRIDE, &astride); k_glGetVertexAttribPointerv(0, GL_VERTEX_ATTRIB_ARRAY_POINTER, &aptr);

  k_glActiveTexture(GL_TEXTURE0); k_glGetIntegerv(0x8D67 /* external binding */, &was_ext);
  GLuint t = texture_of(p, bt709, full);
  if (t) {
    k_glBindTexture(EXT_TEX, t);
    k_glDisable(GL_BLEND); k_glDisable(GL_SCISSOR_TEST); k_glViewport(0, 0, ow, oh); k_glUseProgram(prog);
    for (int i = 1; i < 4; i++) k_glDisableVertexAttribArray(i);
    k_glBindBuffer(GL_ARRAY_BUFFER, 0); k_glEnableVertexAttribArray(0);
    k_glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 0, quad); k_glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
  }
  k_glBindTexture(EXT_TEX, was_ext);
  k_glBindBuffer(GL_ARRAY_BUFFER, abuf);
  if (abuf || aptr) k_glVertexAttribPointer(0, asize, atype, anorm, astride, aptr);
  k_glBindBuffer(GL_ARRAY_BUFFER, was_buf);
  for (int i = 0; i < 4; i++) if (on[i]) k_glEnableVertexAttribArray(i); else k_glDisableVertexAttribArray(i);
  k_glViewport(was_vp[0], was_vp[1], was_vp[2], was_vp[3]); k_glUseProgram(was_prog); k_glActiveTexture(was_unit);
  if (blend) k_glEnable(GL_BLEND);
  if (scissor) k_glEnable(GL_SCISSOR_TEST);
}

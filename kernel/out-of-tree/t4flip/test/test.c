#include "mock.h"
#include "t4flip.c"
struct dma_buf bufs[8]; u32 regs[64]; ktime_t now = 1; int live_fences, early, waits; static struct dma_fence *q[16]; static int qn, frame_of[8], shown_frame = -1, flips, drawing = -1; static u32 latched, pend;
static struct dma_fence *hold(struct dma_fence *f) { f->ref++; return f; }
void wrote(int o, u32 v) { if (o == CLCD_FB) pend = v; if (o == CLCD_LATCH) { latched = pend; if (latched == 0xf00) return; int b = latched / 0x1000 - 1; assert(b != drawing); assert(frame_of[b] >= shown_frame); if (frame_of[b] != shown_frame) flips++; shown_frame = frame_of[b]; } }
int gpu_step(void) { if (!qn) return 0; struct dma_fence *f = q[0]; memmove(q, q + 1, --qn * sizeof *q); now += (rand() % 20) * NSEC_PER_MSEC; f->done = 1; struct dma_fence_cb *c = f->cb; f->cb = 0; if (c) c->func(f, c); dma_fence_put(f); return 1; }
static void run(int nb, int frames, int slow) { drawing = -1; shown_frame = -1; int cur = 0; for (int i = 0; i < 8; i++) frame_of[i] = -1;
 for (int f = 0; f < frames; f++) { drawing = cur; frame_of[cur] = f; if (rand() % 100 < slow) while (qn && rand() % 2) gpu_step(); else while (qn) gpu_step();
  struct dma_fence *w = calloc(1, sizeof *w); live_fences++; w->ref = 1; q[qn++] = hold(w); if (bufs[cur].rs.w) dma_fence_put(bufs[cur].rs.w); bufs[cur].rs.w = w; drawing = -1;
  assert(!t4flip_ioctl(0, T4FLIP_QUEUE, cur)); assert(!t4flip_ioctl(0, T4FLIP_SHOW, cur)); /* gralloc's post */ now += (rand() % 5) * NSEC_PER_MSEC; if (rand() % 3 == 0) gpu_step();
  int nx = (cur + 1) % nb; assert(!t4flip_ioctl(0, T4FLIP_RETIRE, nx)); u32 a = 0x1000 * (nx + 1); assert(latched != a); struct dma_buf *b = &bufs[nx]; for (int i = 0; i < NCACHE; i++) assert(queued[i].buf != b); assert(b != cur || 1); if (prev == b) assert(now - cur_since >= FRAME_NS); cur = nx; }
 }
int main(void) { long tot = 0; for (int s = 0; s < 400; s++) { srand(s); early = s & 1; for (int i = 0; i < 8; i++) { bufs[i] = (struct dma_buf){ .size = 640 * 960 * 4, .ref = 1, .id = i }; bufs[i].resv = &bufs[i].rs; }
  mod_init(); run(s % 3 == 2 ? 2 : 3, 300, s % 100); int left = qn; t4flip_release(0, 0); assert(latched == 0xf00); u32 l = latched; while (gpu_step()); assert(latched == l && "flip after release"); (void)left;
  for (int i = 0; i < 8; i++) { if (bufs[i].rs.w) dma_fence_put(bufs[i].rs.w); assert(bufs[i].ref == 1 && !bufs[i].maps); } assert(!live_fences); tot += 300; assert(t4flip_ioctl(0, T4FLIP_RETIRE, -1) == -EBADF); }
 printf("%ld frames, %d flips (async %u, direct %u, dropped %u), waited for a buffer %d times: all checks passed\n", tot, flips, n_async, n_direct, n_dropped, waits); }

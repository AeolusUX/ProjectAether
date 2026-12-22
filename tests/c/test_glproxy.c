/* runtime/gles/gl_proxy.c with a stand-in GL and SDL for the calls that matter here: fences that are not made,
 * fail, or never finish (B11); a GL thread, shader thread or present thread that cannot take its context (A03);
 * the GL core picked from the CPUs this process may use (A02). Each threaded case runs in a child process of its
 * own, with an alarm, so a deadlock fails the case instead of hanging the run. No GPU or window is used. */
#define _GNU_SOURCE
#define glFenceSync m_glFenceSync
#define glClientWaitSync m_glClientWaitSync
#define glDeleteSync m_glDeleteSync
#define glFinish m_glFinish
#define glGetError m_glGetError
#define glWaitSync m_glWaitSync
#define glGenTextures m_glGenTextures
#define SDL_GL_MakeCurrent m_SDL_GL_MakeCurrent
#define SDL_GL_CreateContext m_SDL_GL_CreateContext
#define SDL_GL_DestroyContext m_SDL_GL_DestroyContext
#define SDL_GL_SetAttribute m_SDL_GL_SetAttribute
#define SDL_GL_SetSwapInterval m_SDL_GL_SetSwapInterval
#define SDL_GL_SwapWindow m_SDL_GL_SwapWindow
#define SDL_GetError m_SDL_GetError
#include "../../runtime/gles/gl_proxy.c"
#include <signal.h>
#include <sys/mman.h>
#include <sys/wait.h>

/* --- the stand-ins ---------------------------------------------------------------------------------------------- */
static int m_fence_null;          /* glFenceSync gives no fence */
static int m_wait_answer;         /* 0: signalled after m_timeouts timeouts; else always this answer */
static int m_timeouts;
static int m_polls, m_finishes, m_deletes, m_fences, m_live;
static GLenum m_error;
GLsync m_glFenceSync(GLenum c, GLbitfield f) {
    (void)c; (void)f;
    __atomic_add_fetch(&m_fences, 1, SEQ);
    if (m_fence_null) return 0;
    __atomic_add_fetch(&m_live, 1, SEQ);
    return (GLsync)(uintptr_t)(0x1000 + m_fences);
}
GLenum m_glClientWaitSync(GLsync s, GLbitfield f, GLuint64 ns) {
    (void)s; (void)f; (void)ns;
    const int n = __atomic_add_fetch(&m_polls, 1, SEQ);
    if (m_wait_answer) return (GLenum)m_wait_answer;
    return n <= m_timeouts ? GL_TIMEOUT_EXPIRED : GL_CONDITION_SATISFIED;
}
void m_glDeleteSync(GLsync s) { (void)s; __atomic_add_fetch(&m_deletes, 1, SEQ); __atomic_sub_fetch(&m_live, 1, SEQ); }
void m_glFinish(void) { __atomic_add_fetch(&m_finishes, 1, SEQ); }
GLenum m_glGetError(void) { GLenum e = m_error; m_error = GL_NO_ERROR; return e; }
void m_glWaitSync(GLsync s, GLbitfield f, GLuint64 t) { (void)s; (void)f; (void)t; }
static int m_gentex_calls, m_gentex_on_gl;
static GLuint m_next_tex = 1;
void m_glGenTextures(GLsizei n, GLuint *t) {
    m_gentex_calls++;
    m_gentex_on_gl += t_gl;
    for (GLsizei i = 0; i < n; i++) t[i] = m_next_tex++;
}

/* which MakeCurrent calls fail, counted from 1 over the whole process; and who has which context */
static int m_mc_fail[8], m_mc_calls;
static __thread void *m_current;
static int m_contexts, m_destroyed;
bool m_SDL_GL_MakeCurrent(SDL_Window *w, SDL_GLContext c) {
    (void)w;
    const int n = __atomic_add_fetch(&m_mc_calls, 1, SEQ);
    for (int i = 0; i < 8; i++) if (m_mc_fail[i] == n) return false;
    m_current = c;
    return true;
}
SDL_GLContext m_SDL_GL_CreateContext(SDL_Window *w) {
    (void)w;
    const int n = __atomic_add_fetch(&m_contexts, 1, SEQ);
    m_current = (void *)(uintptr_t)(0x100 + n);
    return (SDL_GLContext)m_current;
}
bool m_SDL_GL_DestroyContext(SDL_GLContext c) { (void)c; __atomic_add_fetch(&m_destroyed, 1, SEQ); return true; }
bool m_SDL_GL_SetAttribute(SDL_GLAttr a, int v) { (void)a; (void)v; return true; }
bool m_SDL_GL_SetSwapInterval(int i) { (void)i; return true; }
bool m_SDL_GL_SwapWindow(SDL_Window *w) { (void)w; return true; }
const char *m_SDL_GetError(void) { return "stand-in failure"; }
/* what gl_proxy.c needs from the rest of the runtime */
volatile float bifrost_lift[4];
void bifrost_tl(int what, uint32_t id) { (void)what; (void)id; }
void bifrost_vd_wait(uint64_t seq, int who) { (void)seq; (void)who; }

/* --- the checks ------------------------------------------------------------------------------------------------- */
static int g_pass, g_fail;
#define CHECK(what, cond) do { if (cond) { g_pass++; printf("ok   %s\n", what); } else { g_fail++; printf("FAIL %s (line %d)\n", what, __LINE__); } fflush(stdout); } while (0)
static void reset(void) {
    m_fence_null = m_wait_answer = m_timeouts = m_polls = m_finishes = m_deletes = m_fences = m_live = 0;
    m_error = GL_NO_ERROR;
    memset(px_fences, 0, sizeof px_fences); memset(px_fence_bad, 0, sizeof px_fence_bad); memset(px_fence_busy, 0, sizeof px_fence_busy);
    px_fence_gone = 0;
}
/* runs fn in a child; its checks are its exit status and output */
static void in_child(const char *name, void (*fn)(void)) {
    fflush(stdout);
    static int *counts;  /* the child's passes and failures */
    if (!counts) counts = mmap(NULL, 8, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    counts[0] = counts[1] = 0;
    pid_t p = fork();
    if (p == 0) { alarm(20); g_pass = g_fail = 0; fn(); fflush(stdout); counts[0] = g_pass; counts[1] = g_fail; _exit(g_fail ? 1 : 0); }
    int st = 0;
    waitpid(p, &st, 0);
    g_pass += counts[0]; g_fail += counts[1];
    if (WIFSIGNALED(st)) { g_fail++; printf("FAIL %s: ended by signal %d%s\n", name, WTERMSIG(st), WTERMSIG(st) == SIGALRM ? " (a deadlock)" : ""); }
    else if (WEXITSTATUS(st) && !counts[1]) { g_fail++; printf("FAIL %s: exit status %d\n", name, WEXITSTATUS(st)); }
}

static void direct_fences(void) {
    reset(); m_timeouts = 3;
    px_fence(0); px_fence_wait(0);
    CHECK("fence: a fence is waited for until it is signalled", m_polls == 4 && m_deletes == 1 && m_live == 0);
    CHECK("fence: and that is not a failure", !px_fence_lost() && m_finishes == 0 && !px_fence_busy[0]);
    px_fence_wait(0);
    CHECK("fence: waiting for one already seen done asks nothing", m_polls == 4);

    reset(); m_fence_null = 1;
    px_fence(1); px_fence_wait(1);
    CHECK("fence: one that was not made is not taken as done: the GPU is waited for with glFinish", m_finishes == 1);
    CHECK("fence: and the arena's owner is told to turn the arena off", px_fence_lost() && !px_fence_busy[1]);

    reset(); m_wait_answer = GL_WAIT_FAILED; m_error = 0x0507; /* GL_CONTEXT_LOST */
    px_fence(2); px_fence_wait(2);
    CHECK("fence: a failed wait (a lost context) is not taken as done either", m_finishes == 1 && px_fence_lost() && m_live == 0);

    reset(); m_wait_answer = GL_TIMEOUT_EXPIRED;
    px_fence(3); px_fence_wait(3);
    CHECK("fence: one that never finishes is waited for 10 times 1 s at most, then with glFinish", m_polls == PX_FENCE_PATIENCE && m_finishes == 1 && px_fence_lost());
    CHECK("fence: after that it is gone and the slot free", m_live == 0 && !px_fence_busy[3] && !px_fences[3]);

    reset(); m_wait_answer = 0x1234;
    px_fence(4); px_fence_wait(4);
    CHECK("fence: an answer GL does not define is not taken as done", m_finishes == 1 && px_fence_lost());

}

/* the GL thread, started with stand-in contexts */
static SDL_Window *const W = (SDL_Window *)0x77;
static SDL_GLContext const C = (SDL_GLContext)0x55;
static int start(void) { PxWindow pw = { 0 }; return px_start(W, C, &pw); }

static void gl_thread_no_context(void) {
    setenv("BIFROST_SHADER_THREAD", "0", 1);
    m_mc_fail[0] = 1;  /* the GL thread's own MakeCurrent */
    const int r = start();
    CHECK("A03: a GL thread that cannot take the context: px_start says so", r == 0 && !px_on && !px_buf);
    CHECK("A03: and the caller takes the context back (it is free)", m_SDL_GL_MakeCurrent(W, C));
}
static void shader_thread_no_restore(void) {
    unsetenv("BIFROST_SHADER_THREAD");
    m_mc_fail[0] = 2;  /* 1: the GL thread's; 2: taking px_ctx back after the shader context was made */
    const int r = start();
    CHECK("A03: the GL thread without its context after the shader context: px_start fails", r == 0 && !px_on);
    CHECK("A03: the shader context is destroyed and no shader thread runs", m_destroyed == 1 && !pb_on);
}
static void present_thread_fails(void) {
    setenv("BIFROST_SHADER_THREAD", "0", 1);
    setenv("BIFROST_PRESENT_THREAD", "1", 1);
    m_mc_fail[0] = 2;  /* 2: the GL thread's surfaceless MakeCurrent in pt_start */
    const int r = start();
    CHECK("A03: no present thread, but the GL thread has its context back: it starts", r == 1 && px_on && !pt_on);
    CHECK("A03: the present context is destroyed", m_destroyed == 1);
    reset(); m_timeouts = 2;
    px_fence(0); px_fence_wait(0);
    CHECK("fence through the GL thread: waited for there until signalled", m_polls >= 3 && !px_fence_lost());
    reset(); m_fence_null = 1;
    px_fence(1); px_fence_wait(1);
    CHECK("fence through the GL thread: one not made makes the arena's owner turn it off", px_fence_lost() && m_finishes == 1);
}
static void present_thread_no_restore(void) {
    setenv("BIFROST_SHADER_THREAD", "0", 1);
    setenv("BIFROST_PRESENT_THREAD", "1", 1);
    m_mc_fail[0] = 2; m_mc_fail[1] = 3;  /* the surfaceless one, then taking px_ctx back */
    const int r = start();
    CHECK("A03: the GL thread without its context after the present thread's: px_start fails", r == 0 && !px_on && !pt_on);
}
static void present_thread_own_context_fails(void) {
    setenv("BIFROST_SHADER_THREAD", "0", 1);
    setenv("BIFROST_PRESENT_THREAD", "1", 1);
    m_mc_fail[0] = 3;  /* 1 GL thread, 2 surfaceless, 3 the present thread's own */
    const int r = start();
    CHECK("A03: a present thread that cannot take its context ends; the GL thread goes on without it", r == 1 && px_on && !pt_on);
}
/* on the GL thread a new fence also looks at the older ones, without waiting */
static void thread_fences(void) {
    setenv("BIFROST_SHADER_THREAD", "0", 1);
    CHECK("the GL thread starts", start() == 1 && px_on);
    reset(); m_timeouts = 1000;
    px_fence(5); px_fence(6);
    px_fence_wait(7);  /* never set: returns at once; and every call before it has run */
    px_sync((void (*)(void *))free, NULL);
    CHECK("fence: the older pending fence is looked at and kept", px_fences[5] && px_fence_busy[5] && m_polls >= 1 && m_finishes == 0);
    __atomic_store_n(&m_polls, 1000, SEQ);  /* from now on signalled */
    px_fence(7);
    px_sync((void (*)(void *))free, NULL);
    CHECK("fence: and seen done at a later fence", !px_fences[5] && !px_fence_busy[5] && !px_fences[6] && !px_fence_busy[6] && !px_fence_lost());
    reset(); m_fence_null = 1; px_fence(0);
    px_sync((void (*)(void *))free, NULL);
    m_fence_null = 0; px_fence(1);
    px_sync((void (*)(void *))free, NULL);
    CHECK("fence: one that was not made, noticed by the next one, is waited for with glFinish too", m_finishes == 1 && px_fence_lost() && !px_fence_busy[0]);
    px_fence_wait(1);
    CHECK("fence: the next one is waited for as usual", !px_fence_busy[1] && m_finishes == 1);
}
/* P05: texture names from a pool on the recording thread */
static void *other_gen(void *u) { GLuint t; px_glGenTextures(1, &t); *(GLuint *)u = t; return NULL; }
static void texture_pool(void) {
    setenv("BIFROST_SHADER_THREAD", "0", 1);
    CHECK("the GL thread starts", start() == 1 && px_on);
    const unsigned long long w0 = px_wait_count();
    GLuint names[200];
    int unique = 1, inorder = 1;
    for (int i = 0; i < 100; i++) px_glGenTextures(1, &names[i]);
    px_glGenTextures(3, &names[100]);
    for (int i = 0; i < 103; i++) { for (int j = 0; j < i; j++) unique &= names[i] != names[j]; inorder &= !i || names[i] == names[i - 1] + 1; }
    CHECK("P05: 103 names in 2 waits for the GL thread, not 101", m_gentex_calls == 2 && px_tex_fills == 2 && px_tex_names == 103);
    CHECK("P05: made on the GL thread, each name once, in GL's order", m_gentex_on_gl == 2 && unique && inorder);
    CHECK("P05: the waits are counted where the renderer counts them", px_wait_count() - w0 >= 2);
    GLuint o = 0; pthread_t th; pthread_create(&th, NULL, other_gen, &o); pthread_join(th, NULL);
    CHECK("P05: another thread asks GL itself (one more wait), and gets a name not in the pool", m_gentex_calls == 3 && o == 129);
    GLuint big[100]; px_glGenTextures(100, big);
    CHECK("P05: more than the pool at once: asked of GL as one call", m_gentex_calls == 4 && big[0] == 130);
    px_SDL_GL_DestroyContext(C);
    CHECK("P05: the pool goes with the context", px_tex_n == 0);
}
static void normal_start(void) {
    unsetenv("BIFROST_SHADER_THREAD");
    setenv("BIFROST_PRESENT_THREAD", "1", 1);
    const int r = start();
    CHECK("A03: with every context working, the GL, shader and present threads run", r == 1 && px_on && pb_on && pt_on);
}

/* A02 */
static int cpus_of(pid_t tid, cpu_set_t *s) { CPU_ZERO(s); return sched_getaffinity(tid, sizeof(*s), s); }
static void *idle(void *u) { (void)u; for (;;) pause(); return NULL; }
static int g_pin_r, g_pin_cpu;
static cpu_set_t g_pin_after;
static void *pin_thread(void *u) {
    (void)u;
    g_pin_r = px_pin_gl();
    cpu_set_t s; cpus_of(0, &s); g_pin_after = s;
    g_pin_cpu = CPU_COUNT(&s) == 1 ? sched_getcpu() : -1;
    return NULL;
}
static pid_t tid_of(pthread_t t) { (void)t; return 0; }
static int g_ncpu;
static void pin_with(const int *cpus, int n, const char *name) {
    cpu_set_t want; CPU_ZERO(&want);
    for (int i = 0; i < n; i++) CPU_SET(cpus[i], &want);
    if (sched_setaffinity(0, sizeof want, &want) != 0) { printf("skip %s: cannot restrict to those CPUs\n", name); return; }
    /* a thread with the whole mask, one with only the last CPU, one without it */
    static pid_t t_all, t_last, t_other;
    pthread_t a, b, c;
    pthread_create(&a, NULL, idle, NULL);
    cpu_set_t last; CPU_ZERO(&last); CPU_SET(cpus[n - 1], &last);
    cpu_set_t other; CPU_ZERO(&other); CPU_SET(cpus[0], &other);
    pthread_create(&b, NULL, idle, NULL); pthread_setaffinity_np(b, sizeof last, &last);
    pthread_create(&c, NULL, idle, NULL); pthread_setaffinity_np(c, sizeof other, &other);
    (void)tid_of; (void)t_all; (void)t_last; (void)t_other;
    setenv("BIFROST_AFFINITY", "1", 1);
    pthread_t g; pthread_create(&g, NULL, pin_thread, NULL); pthread_join(g, NULL);
    char m[200];
    cpu_set_t sa, sb, sc, me;
    pthread_getaffinity_np(a, sizeof sa, &sa); pthread_getaffinity_np(b, sizeof sb, &sb); pthread_getaffinity_np(c, sizeof sc, &sc);
    cpus_of(0, &me);
    if (n < PX_PIN_MIN) {
        snprintf(m, sizeof m, "A02 %s: fewer than %d CPUs allowed: nothing is changed", name, PX_PIN_MIN);
        CHECK(m, g_pin_r == 0 && CPU_EQUAL(&g_pin_after, &want) && CPU_EQUAL(&sa, &want) && CPU_EQUAL(&me, &want));
        return;
    }
    cpu_set_t rest = want; CPU_CLR(cpus[n - 1], &rest);
    snprintf(m, sizeof m, "A02 %s: the GL thread gets the last allowed CPU (%d), not the last online one", name, cpus[n - 1]);
    CHECK(m, g_pin_r == 1 && CPU_COUNT(&g_pin_after) == 1 && CPU_ISSET(cpus[n - 1], &g_pin_after));
    snprintf(m, sizeof m, "A02 %s: the other threads keep the allowed CPUs but that one", name);
    CHECK(m, CPU_EQUAL(&sa, &rest) && CPU_EQUAL(&me, &rest));
    snprintf(m, sizeof m, "A02 %s: a thread allowed only that CPU keeps it; one without it is not touched", name);
    CHECK(m, CPU_EQUAL(&sb, &last) && CPU_EQUAL(&sc, &other));
    px_off_gl_core();
    cpu_set_t back; cpus_of(0, &back);
    snprintf(m, sizeof m, "A02 %s: a helper of the GL thread goes to the other CPUs", name);
    CHECK(m, CPU_EQUAL(&back, &rest));
    px_unpin();
    pthread_getaffinity_np(a, sizeof sa, &sa);
    snprintf(m, sizeof m, "A02 %s: when the GL thread does not start, the moved threads get the CPU back", name);
    CHECK(m, CPU_EQUAL(&sa, &want) && !px_pinned);
}
static void pin_full(void) { int c[CPU_SETSIZE], n = 0; for (int i = 0; i < g_ncpu; i++) c[n++] = i; pin_with(c, n, "all CPUs"); }
static void pin_sparse(void) { int c[4] = { 0, 2, 4, 6 }; if (g_ncpu < 7) { printf("skip sparse: %d CPUs\n", g_ncpu); return; } pin_with(c, 4, "CPUs 0,2,4,6"); }
static void pin_sparse_high(void) { int c[4] = { 1, 3, 5, 7 }; if (g_ncpu < 8) { printf("skip sparse: %d CPUs\n", g_ncpu); return; } pin_with(c, 4, "CPUs 1,3,5,7"); }
static void pin_three(void) { int c[3] = { 0, 1, 2 }; if (g_ncpu < 3) return; pin_with(c, 3, "CPUs 0-2"); }
static void pin_off(void) {
    unsetenv("BIFROST_AFFINITY");
    cpu_set_t before; cpus_of(0, &before);
    CHECK("A02: off by default: nothing is changed", px_pin_gl() == 0 && !px_pinned);
    setenv("BIFROST_AFFINITY", "0", 1);
    CHECK("A02: BIFROST_AFFINITY=0: nothing is changed", px_pin_gl() == 0);
    cpu_set_t after; cpus_of(0, &after);
    CHECK("A02: the mask is as it was", CPU_EQUAL(&before, &after));
}

int main(void) {
    cpu_set_t s; cpus_of(0, &s); g_ncpu = CPU_COUNT(&s);
    printf("(%d CPUs allowed here)\n", g_ncpu);
    direct_fences();
    in_child("gl thread without a context", gl_thread_no_context);
    in_child("shader context restore fails", shader_thread_no_restore);
    in_child("present thread fails", present_thread_fails);
    in_child("present restore fails", present_thread_no_restore);
    in_child("present thread's own context fails", present_thread_own_context_fails);
    in_child("fences on the GL thread", thread_fences);
    in_child("texture name pool", texture_pool);
    in_child("all threads start", normal_start);
    in_child("affinity off", pin_off);
    in_child("affinity all", pin_full);
    in_child("affinity sparse", pin_sparse);
    in_child("affinity sparse high", pin_sparse_high);
    in_child("affinity three", pin_three);
    printf("glproxy: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail != 0;
}

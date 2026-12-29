/* #2617: Set/GetModuleControl of the T33 against the bit moves of vendor libimp 2.0.2.1 (md5 818b0f11), with a driver that
 * keeps the low 22 bits of the TOP word.  The T32 build passes the word unchanged (vendor T32 2.2.0, device word 0 == 0). */
#include "../../src/t32/openimp_t32_tuning.c"
#include <stdarg.h>

int openimp_log_level;
void imp_log_emit(int prio, const char *tag, const char *fmt, ...) { (void)prio; (void)tag; (void)fmt; }

/* Set 0x112718..0x1127b4: ext rN,api,from / ins top,rN,to */
static const unsigned char set_tab[][2] = {
    {0,0},{1,1},{1,2},{2,3},{3,4},{4,5},{5,6},{6,7},{7,8},{8,9},{9,10},{10,11},{11,12},{12,13},{13,14},{14,15},{15,16},
    {16,17},{17,18},{18,19},{19,20},
};
/* Get 0x112d64..0x112dfc: top bit -> api bit; api 1 = both of top 1, 2 (0x112d5c..0x112d6c); 0x112e00 / 04: api 21, 22 = 1 */
static const unsigned char get_tab[][2] = {
    {0,0},{3,2},{4,3},{5,4},{6,5},{7,6},{8,7},{9,8},{10,9},{11,10},{12,11},{13,12},{14,13},{15,14},{16,15},{17,16},{18,17},
    {19,18},{20,19},
};
#define N(a) (sizeof(a) / sizeof((a)[0]))

static volatile uint32_t top, sets, gets;    /* volatile: glibc declares ioctl as leaf, so gcc would keep old values */
static volatile int fail_get, bad;

int __wrap_ioctl(int fd, unsigned long rq, ...)
{
    va_list v; T32TunReq *r; uint32_t *p;

    va_start(v, rq); r = va_arg(v, T32TunReq *); va_end(v);
    if (fd != 77 || (uint32_t)rq != T32_TUN_IOC || r->id != ID_MODULE_CTL || r->vinum != 2) {
        bad++;
        return -1;
    }
    p = (uint32_t *)(uintptr_t)r->value;
    if (r->dir == T32_GET) {
        gets++;
        if (fail_get)
            return -1;
        *p = top & 0x3fffff;
    } else {
        sets++;
        top = (top & ~0x3fffffu) | (*p & 0x3fffff);
    }
    return 0;
}

static uint32_t v_set(uint32_t api, uint32_t cur)
{
    unsigned i;

    for (i = 0; i < N(set_tab); i++)
        cur = (cur & ~(1u << set_tab[i][1])) | (((api >> set_tab[i][0]) & 1) << set_tab[i][1]);
    return cur;
}

static uint32_t v_get(uint32_t t, uint32_t user)
{
    unsigned i;

    for (i = 0; i < N(get_tab); i++)
        user = (user & ~(1u << get_tab[i][1])) | (((t >> get_tab[i][0]) & 1) << get_tab[i][1]);
    user = (user & ~2u) | ((t & 6) == 6 ? 2 : 0);
    return user | 3u << 21;
}

#define CHK(c, ...) do { if (!(c)) { if (bad++ < 12) { printf("FAIL %d: ", __LINE__); printf(__VA_ARGS__); puts(""); } } } while (0)

static void one(uint32_t api, uint32_t t, uint32_t user)
{
    static IMPISPModuleCtl m;   /* static: the driver gets a 32-bit pointer */
    uint32_t want;

#ifdef PLATFORM_T33
    want = v_get(t & 0x3fffff, user);
#else
    want = t & 0x3fffff; (void)v_get;
#endif
    top = t; m.key = user;
    CHK(IMP_ISP_Tuning_GetModuleControl(2, &m) == 0 && m.key == want, "get top %08x user %08x: %08x, vendor %08x", t, user, m.key, want);
#ifdef PLATFORM_T33
    want = v_set(api, t);
#else
    want = (t & ~0x3fffffu) | (api & 0x3fffff); (void)v_set;
#endif
    top = t; m.key = api;
    CHK(IMP_ISP_Tuning_SetModuleControl(2, &m) == 0 && top == want, "set api %08x top %08x: %08x, vendor %08x", api, t, top, want);
    CHK(m.key == api, "set changed the caller's word");
    /* Get, then Set of the same word: the ISP stays as it is (GIB halves equal, as every Set leaves them) */
    if (((t >> 1) & 1) == ((t >> 2) & 1)) {
        top = t; m.key = 0;
        IMP_ISP_Tuning_GetModuleControl(2, &m);
        IMP_ISP_Tuning_SetModuleControl(2, &m);
        CHK(top == t, "get + set: top %08x -> %08x", t, top);
    }
}

static int run(void *arg)
{
    static IMPISPModuleCtl m;
    uint32_t x = 2617, i;

    (void)arg;
    tun.fd = 77;
    for (i = 0; i < 32; i++) {
        one(1u << i, 0, 0); one(~(1u << i), 0x3fffff, ~0u);
        one(0, 1u << i, 0); one(~0u, ~(1u << i), ~0u);
    }
    for (i = 0; i < 200000; i++) {
        uint32_t a, b;
        x = x * 1664525 + 1013904223; a = x ^ x >> 13; x = x * 1664525 + 1013904223; b = x ^ x >> 15; x = x * 1664525 + 1013904223;
        one(a, b, x);
    }
#ifdef PLATFORM_T33     /* measured on .122, stock libimp */
    top = 0x200008; m.key = 0; IMP_ISP_Tuning_GetModuleControl(2, &m); CHK(m.key == 0x600004, "day word %08x", m.key);
    top = 0x24c098; m.key = 0; IMP_ISP_Tuning_GetModuleControl(2, &m); CHK(m.key == 0x62604c, "night word %08x", m.key);
    top = 0x200008; m.key = 0x600004; m.bitBypassMDNS = 1; IMP_ISP_Tuning_SetModuleControl(2, &m); CHK(top == 0x201008, "MDNS: top %08x", top);
#endif
    CHK(IMP_ISP_Tuning_SetModuleControl(2, NULL) == E_NULL && IMP_ISP_Tuning_GetModuleControl(2, NULL) == E_NULL, "NULL");
    CHK(IMP_ISP_Tuning_SetModuleControl(4, &m) == E_VI && IMP_ISP_Tuning_GetModuleControl(4, &m) == E_VI, "VI 4");
    fail_get = 1; m.key = 5;
    CHK(IMP_ISP_Tuning_GetModuleControl(2, &m) == E_IOCTL && m.key == 5, "failed get changes the word");
#ifdef PLATFORM_T33
    sets = 0;
    CHK(IMP_ISP_Tuning_SetModuleControl(2, &m) == E_IOCTL && !sets, "set without the running word");
#endif
    printf("modctl2617 %s: %s (%u sets, %u gets)\n",
#ifdef PLATFORM_T33
           "t33",
#else
           "t32",
#endif
           bad ? "FAIL" : "ok", sets, gets);
    return bad != 0;
}

/* the library hands stack addresses to the driver as 32 bits: run on a stack below 4 GiB */
#include <sys/mman.h>
#include <ucontext.h>
static ucontext_t back, low;
static int result = 1;
static void entry(void) { result = run(NULL); }

int main(void)
{
    char *st = mmap(NULL, 1 << 20, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT, -1, 0);

    if (st == MAP_FAILED || getcontext(&low))
        return 1;
    low.uc_stack.ss_sp = st; low.uc_stack.ss_size = 1 << 20; low.uc_link = &back;
    makecontext(&low, entry, 0);
    swapcontext(&back, &low);
    return result;
}

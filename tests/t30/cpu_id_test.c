/* T30 chip name and vendor CPU id (#2345, review S-16 / S2-09): the real
 * src/t31/openimp_t31_state.c and src/t40/openimp_p0.c read the SoC registers
 * through a fake /dev/mem. Table: vendor T30 1.0.5 get_cpu_id 0x21b64 and
 * IMP_System_GetCPUInfo 0x2293c. The id is cached, so one process per row. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

const char *IMP_System_GetCPUInfo(void);
int32_t is_support_simd128(void);

int OpenIMP_HelixBitstream_Init(void) { return 0; }
void OpenIMP_HelixBitstream_Exit(void) {}
void OpenIMP_HelixJpeg_Exit(void) {}

static uint32_t reg_soc, reg_cppsr, reg_sub;

/* the sources are built with -Dopen=fake_open -Dmmap=fake_mmap ... */
int fake_open(const char *path, int flags, ...)
{
    (void)flags;
    return strcmp(path, "/dev/mem") == 0 && reg_soc != 0xffffffffu ? 1000 : -1;
}

int fake_close(int fd) { (void)fd; return 0; }

void *fake_mmap(void *addr, size_t len, int prot, int flags, int fd, long off)
{
    static uint32_t page[3][1024];

    (void)addr; (void)len; (void)prot; (void)flags; (void)fd;
    page[0][0x2c / 4] = reg_soc;
    page[1][0x34 / 4] = reg_cppsr;
    page[2][0x238 / 4] = reg_sub;
    return off == 0x13000000 ? page[0] : off == 0x10000000 ? page[1] :
           off == 0x13540000 ? (void *)page[2] : MAP_FAILED;
}

int fake_munmap(void *addr, size_t len) { (void)addr; (void)len; return 0; }

int main(void)
{
    static const struct {
        uint32_t soc, cppsr, sub;
        const char *name;
        int simd;       /* without mxu_v2: vendor mask 0xf89, ids 7..11 */
    } row[] = {
        { 0x10030000u, 0x01, 0x33330000u, "T30-Lite", 0 },
        { 0x10030000u, 0x01, 0x11110000u, "T30-N", 1 },
        { 0x10030000u, 0x01, 0x22220000u, "T30-X", 1 },
        { 0x10030000u, 0x01, 0x44440000u, "T30-A", 1 },
        { 0x10030000u, 0x01, 0x55550000u, "T30-Z", 1 },
        { 0x10030000u, 0x01, 0x66660000u, "T30-ZB", 1 },
        { 0x10030000u, 0x01, 0x00000000u, "T30-X", 1 },
        { 0x10030000u, 0x10, 0x11110000u, "T30-Lite", 0 },
        { 0xffffffffu, 0, 0, "T30-X", 1 },      /* no /dev/mem */
    };
    int i, st, fails = 0;

    for (i = 0; i < (int)(sizeof(row) / sizeof(row[0])); i++) {
        fflush(NULL);
        if (fork() == 0) {
            const char *name;
            int simd;

            reg_soc = row[i].soc;
            reg_cppsr = row[i].cppsr;
            reg_sub = row[i].sub;
            name = IMP_System_GetCPUInfo();
            simd = is_support_simd128();
            if (strcmp(name, row[i].name) != 0 || simd != row[i].simd) {
                fprintf(stderr, "FAIL row %d: %s simd %d, vendor %s simd %d\n",
                        i, name, simd, row[i].name, row[i].simd);
                _exit(1);
            }
            _exit(0);
        }
        wait(&st);
        fails += st != 0;
    }
    printf("t30 cpu_id: %s\n", fails ? "FAIL" : "PASS");
    return fails != 0;
}

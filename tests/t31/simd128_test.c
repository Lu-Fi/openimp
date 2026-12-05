/*
 * is_support_simd128 decision vs the vendor libimp (#1193): vectors from
 * tools/internal_syms_oracle.py simd (vendor T10/T20/T21/T23/T30/T31 libimp
 * under unicorn). Built once per PLATFORM_*; argv[2] = SoC names it covers.
 * Line: S <soc> <mxu_v2> <cpu_id> <closesimd exists> <vendor result>
 */
#include <stdio.h>
#include <string.h>
#include "openimp_simd128.h"

int main(int argc, char **argv)
{
    char line[256], soc[8];
    int proc, id, cl, want, n = 0, bad = 0;
    FILE *f;

    if (argc < 3)
        return 2;
    f = fopen(argv[1], "r");
    if (!f)
        return 2;
    while (fgets(line, sizeof(line), f)) {
        if (sscanf(line, "S %7s %d %d %d %d", soc, &proc, &id, &cl, &want) != 5)
            continue;
        if (!strstr(argv[2], soc))
            continue;
        n++;
        if (openimp_simd128_decide(proc, (int32_t)id, cl) != want) {
            if (bad++ < 10)
                fprintf(stderr, "MISMATCH %s proc=%d id=%d closesimd=%d: ours %d vendor %d\n",
                        soc, proc, id, cl, openimp_simd128_decide(proc, (int32_t)id, cl), want);
        }
    }
    fclose(f);
    printf("simd128 %s: %d vectors, %d differences\n", argv[2], n, bad);
    return n > 0 && bad == 0 ? 0 : 1;
}

/* compares the two tables of lib_layout.c */
#include <stdio.h>
#include <string.h>

struct row { const char *name; size_t value; };
extern const struct row pub_layout[], lib_layout[];

int main(int argc, char **argv)
{
    int i, bad = 0;

    for (i = 0; pub_layout[i].name && lib_layout[i].name; i++) {
        if (strcmp(pub_layout[i].name, lib_layout[i].name))
            return 2;
        if (pub_layout[i].value != lib_layout[i].value) {
            printf("FAIL %s %s: public %zu, library %zu\n", argc > 1 ? argv[1] : "", pub_layout[i].name,
                   pub_layout[i].value, lib_layout[i].value);
            bad = 1;
        }
    }
    if (pub_layout[i].name || lib_layout[i].name)
        return 2;
    if (!bad)
        printf("library layout %s: %d sizes / offsets of the OSD and IVS types equal\n", argc > 1 ? argv[1] : "", i);
    return bad;
}

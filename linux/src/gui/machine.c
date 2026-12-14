#include "llt/machine.h"

#include <linux/limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/utsname.h>

// Use public DMI fields only. Serial numbers and UUIDs are not needed.
static void read_dmi(const char *field, char *out, size_t size) {
    const char *root = getenv("LLT_SYSFS_ROOT");
    char path[PATH_MAX];
    int n = snprintf(path, sizeof path, "%s/class/dmi/id/%s",
                     root && *root ? root : "/sys", field);
    if (n < 0 || (size_t)n >= sizeof path) return;
    FILE *f = fopen(path, "r");
    if (!f) return;
    if (fgets(out, (int)size, f)) out[strcspn(out, "\r\n")] = 0;
    fclose(f);
}

void llt_read_machine(llt_machine_info *info) {
    *info = (llt_machine_info){0};
    read_dmi("product_version", info->model, sizeof info->model);
    if (!*info->model || !strcmp(info->model, "None"))
        read_dmi("product_name", info->model, sizeof info->model);
    read_dmi("bios_version", info->bios, sizeof info->bios);
    struct utsname os;
    if (uname(&os) == 0)
        snprintf(info->kernel, sizeof info->kernel, "%s", os.release);
}

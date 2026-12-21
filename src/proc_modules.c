#include "da_internal.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* /proc/modules: "name size refs used_by deps state address" per line. */
int da_collect_proc_modules(da_queue *q, uint32_t max_records) {
    FILE *f = fopen("/proc/modules", "r");
    if (!f) {
        return -1;
    }
    char line[4096];
    uint32_t count = 0;
    int rc = 0;

    while (fgets(line, sizeof line, f)) {
        if (max_records && count >= max_records) {
            break;
        }
        char *save = NULL;
        char *name = strtok_r(line, " \t\r\n", &save);
        char *size = strtok_r(NULL, " \t\r\n", &save);
        char *refs = strtok_r(NULL, " \t\r\n", &save);
        char *used = strtok_r(NULL, " \t\r\n", &save);
        if (!name || !size || !refs) {
            continue;
        }
        uint64_t module_size = strtoull(size, NULL, 10);
        uint64_t module_refs = strtoull(refs, NULL, 10);
        const char *used_by = (used && strcmp(used, "-") != 0) ? used : "";
        if (da_queue_push(q, DA_EV_MODULE, DA_SRC_PROC, 0, 0, 0, module_size,
                          module_refs, 0, name, used_by, NULL, NULL, NULL,
                          NULL, NULL, NULL, NULL, 0) != 0) {
            rc = -1;
            break;
        }
        count++;
    }
    fclose(f);
    return rc;
}

#include "da_internal.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

static int read_text(const char *path, char *buf, size_t len) {
    buf[0] = '\0';
    FILE *f = fopen(path, "r");
    if (!f) {
        return -1;
    }
    if (!fgets(buf, (int)len, f)) {
        fclose(f);
        return 0;
    }
    fclose(f);
    size_t n = strlen(buf);
    while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r' ||
                     buf[n - 1] == ' ' || buf[n - 1] == '\t')) {
        buf[--n] = '\0';
    }
    return 0;
}

static void read_driver(const char *dev_path, char *out, size_t len) {
    out[0] = '\0';
    char link_path[PATH_MAX];
    char target[PATH_MAX];
    snprintf(link_path, sizeof link_path, "%s/driver", dev_path);
    ssize_t n = readlink(link_path, target, sizeof target - 1);
    if (n <= 0) {
        return;
    }
    target[n] = '\0';
    const char *base = strrchr(target, '/');
    base = base ? base + 1 : target;
    snprintf(out, len, "%s", base);
}

static void attr_path(char *out, size_t len, const char *dir,
                      const char *name, const char *attr) {
    snprintf(out, len, "%s/%s/%s", dir, name, attr);
}

int da_collect_sysfs_usb(da_queue *q, uint32_t max_records) {
    const char *dir = "/sys/bus/usb/devices";
    DIR *d = opendir(dir);
    if (!d) {
        return -1;
    }
    struct dirent *de;
    uint32_t count = 0;
    int rc = 0;

    while ((de = readdir(d))) {
        if (de->d_name[0] == '.') {
            continue;
        }
        if (max_records && count >= max_records) {
            break;
        }
        char path[PATH_MAX];
        char vendor[128], product_id[128], product[256], manufacturer[256];
        char busnum[32], devnum[32], driver[128];

        attr_path(path, sizeof path, dir, de->d_name, "idVendor");
        if (read_text(path, vendor, sizeof vendor) != 0 || !vendor[0]) {
            continue; /* interface entries have no idVendor */
        }
        attr_path(path, sizeof path, dir, de->d_name, "idProduct");
        read_text(path, product_id, sizeof product_id);
        attr_path(path, sizeof path, dir, de->d_name, "product");
        read_text(path, product, sizeof product);
        attr_path(path, sizeof path, dir, de->d_name, "manufacturer");
        read_text(path, manufacturer, sizeof manufacturer);
        attr_path(path, sizeof path, dir, de->d_name, "busnum");
        read_text(path, busnum, sizeof busnum);
        attr_path(path, sizeof path, dir, de->d_name, "devnum");
        read_text(path, devnum, sizeof devnum);
        char dev_path[PATH_MAX];
        snprintf(dev_path, sizeof dev_path, "%s/%s", dir, de->d_name);
        read_driver(dev_path, driver, sizeof driver);

        if (da_queue_push(q, DA_EV_USB_DEVICE, DA_SRC_SYSFS, 0, 0, 0,
                          strtoull(busnum, NULL, 10),
                          strtoull(devnum, NULL, 10), 0, de->d_name, "usb",
                          driver, vendor, product_id, product, manufacturer,
                          NULL, NULL, 0) != 0) {
            rc = -1;
            break;
        }
        count++;
    }
    closedir(d);
    return rc;
}

static const char *pci_class_name(unsigned base) {
    switch (base) {
    case 0x01: return "mass storage controller";
    case 0x02: return "network controller";
    case 0x03: return "display controller";
    case 0x04: return "multimedia controller";
    case 0x05: return "memory controller";
    case 0x06: return "bridge";
    case 0x07: return "communication controller";
    case 0x08: return "system peripheral";
    case 0x09: return "input device controller";
    case 0x0a: return "docking station";
    case 0x0b: return "processor";
    case 0x0c: return "serial bus controller";
    case 0x0d: return "wireless controller";
    case 0x0e: return "intelligent controller";
    case 0x0f: return "satellite controller";
    case 0x10: return "encryption controller";
    case 0x11: return "signal processing controller";
    case 0x12: return "processing accelerator";
    case 0x13: return "non-essential instrumentation";
    case 0xff: return "unassigned class";
    default: return "unknown";
    }
}

int da_collect_sysfs_pci(da_queue *q, uint32_t max_records) {
    const char *dir = "/sys/bus/pci/devices";
    DIR *d = opendir(dir);
    if (!d) {
        return -1;
    }
    struct dirent *de;
    uint32_t count = 0;
    int rc = 0;

    while ((de = readdir(d))) {
        if (de->d_name[0] == '.') {
            continue;
        }
        if (max_records && count >= max_records) {
            break;
        }
        char path[PATH_MAX];
        char vendor[64], device[64], class_id[64], driver[128];
        attr_path(path, sizeof path, dir, de->d_name, "vendor");
        if (read_text(path, vendor, sizeof vendor) != 0 || !vendor[0]) {
            continue;
        }
        attr_path(path, sizeof path, dir, de->d_name, "device");
        read_text(path, device, sizeof device);
        attr_path(path, sizeof path, dir, de->d_name, "class");
        read_text(path, class_id, sizeof class_id);
        char dev_path[PATH_MAX];
        snprintf(dev_path, sizeof dev_path, "%s/%s", dir, de->d_name);
        read_driver(dev_path, driver, sizeof driver);

        unsigned long class_val = strtoul(class_id, NULL, 16);
        unsigned base = (unsigned)((class_val >> 16) & 0xff);
        const char *class_name = pci_class_name(base);

        unsigned domain = 0, bus = 0, slot = 0, func = 0;
        sscanf(de->d_name, "%x:%x:%x.%x", &domain, &bus, &slot, &func);
        uint64_t devfn = ((uint64_t)slot << 3) | func;

        if (da_queue_push(q, DA_EV_PCI_DEVICE, DA_SRC_SYSFS, 0, 0, 0, domain,
                          bus, devfn, de->d_name, "pci", driver, vendor,
                          device, class_name, class_id, NULL, NULL, 0) != 0) {
            rc = -1;
            break;
        }
        count++;
    }
    closedir(d);
    return rc;
}

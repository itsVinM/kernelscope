#include "da_internal.h"

#include <errno.h>

#ifdef DA_WITH_UDEV

#include <libudev.h>

int da_collect_udev(da_queue *q, uint32_t max_records) {
    struct udev *udev = udev_new();
    if (!udev) {
        errno = ENOMEM;
        return -1;
    }
    struct udev_enumerate *en = udev_enumerate_new(udev);
    if (!en) {
        udev_unref(udev);
        errno = ENOMEM;
        return -1;
    }
    udev_enumerate_add_match_subsystem(en, "usb");
    udev_enumerate_scan_devices(en);

    struct udev_list_entry *devices = udev_enumerate_get_list_entry(en);
    struct udev_list_entry *entry;
    uint32_t count = 0;
    int rc = 0;

    udev_list_entry_foreach(entry, devices) {
        if (max_records && count >= max_records) {
            break;
        }
        const char *syspath = udev_list_entry_get_name(entry);
        struct udev_device *dev = udev_device_new_from_syspath(udev, syspath);
        if (!dev) {
            continue;
        }
        const char *vendor = udev_device_get_property_value(dev, "ID_VENDOR_ID");
        if (vendor) {
            const char *devpath = udev_device_get_devpath(dev);
            const char *driver =
                udev_device_get_property_value(dev, "DRIVER");
            const char *product =
                udev_device_get_property_value(dev, "ID_MODEL_ID");
            const char *name = udev_device_get_property_value(dev, "ID_MODEL");
            const char *serial =
                udev_device_get_property_value(dev, "ID_SERIAL_SHORT");
            if (da_queue_push(q, DA_EV_USB_DEVICE, DA_SRC_UDEV, 0, 0, 0, 0,
                              0, 0, devpath ? devpath : syspath, "usb",
                              driver ? driver : "unknown", vendor,
                              product ? product : "", name ? name : "",
                              serial ? serial : "", NULL, NULL, NULL, 0) !=
                0) {
                rc = -1;
                udev_device_unref(dev);
                break;
            }
            count++;
        }
        udev_device_unref(dev);
    }

    udev_enumerate_unref(en);
    udev_unref(udev);
    return rc;
}

#else /* !DA_WITH_UDEV */

int da_collect_udev(da_queue *q, uint32_t max_records) {
    (void)q;
    (void)max_records;
    errno = ENOTSUP;
    return -1;
}

#endif

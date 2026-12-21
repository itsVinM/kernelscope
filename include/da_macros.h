#ifndef DA_MACROS_H
#define DA_MACROS_H

#include <stddef.h>
#include <stdint.h>

/*
 * Macro toolkit for the C engine. These are deliberately used for
 * declarative tables, bit masks, and repetitive ownership/vector plumbing;
 * the public ABI in da_collector.h stays plain POD.
 */

#define DA_ARRAY_LEN(array) (sizeof(array) / sizeof((array)[0]))
#define DA_UNUSED(value) ((void)(value))
#define DA_MIN(a, b) ((a) < (b) ? (a) : (b))
#define DA_MAX(a, b) ((a) > (b) ? (a) : (b))

/* Bit helpers. */
#define DA_BIT(index) (1u << (index))
#define DA_BIT_MASK(width) (DA_BIT(width) - 1u)
#define DA_HAS_BIT(mask, bit) (((mask) & (bit)) != 0u)
#define DA_SET_BIT(mask, bit) ((mask) |= (bit))
#define DA_CLEAR_BIT(mask, bit) ((mask) &= ~(bit))
#define DA_TOGGLE_BIT(mask, bit) ((mask) ^= (bit))
#define DA_CTZ(mask) (__builtin_ctz((unsigned)(mask)))
#define DA_CLZ(mask) (__builtin_clz((unsigned)(mask)))
#define DA_POPCOUNT(mask) (__builtin_popcount((unsigned)(mask)))
#define DA_MASK_SHIFT(value, shift, width) \
    (((uint32_t)(value) >> (shift)) & DA_BIT_MASK(width))
#define DA_MASK_PACK(value, shift, width) \
    ((((uint32_t)(value)) & DA_BIT_MASK(width)) << (shift))
#define DA_BITFIELD_GET(reg, shift, width) \
    DA_MASK_SHIFT((reg), (shift), (width))
#define DA_BITFIELD_SET(reg, shift, width, value)                           \
    do {                                                                    \
        (reg) = ((reg) & ~(DA_BIT_MASK(width) << (shift))) |                \
                DA_MASK_PACK((value), (shift), (width));                    \
    } while (0)

/* Declarative enum/name tables (X-macros). */
#define DA_PLATFORM_LIST(X) \
    X(DA_PLATFORM_LINUX, "linux") \
    X(DA_PLATFORM_CONTAINER, "container")

#define DA_SOURCE_KEY_LIST(X) \
    X(DA_KEY_MODULES, 0, DA_SRC_PROC, "lsmod") \
    X(DA_KEY_USB, 1, DA_SRC_SYSFS_USB, "lsusb") \
    X(DA_KEY_PCI, 2, DA_SRC_SYSFS_PCI, "lspci") \
    X(DA_KEY_KERNEL_LOG, 3, DA_SRC_KMSG, "kernel_log")

#define DA_SEVERITY_LIST(X) \
    X(DA_SEV_INFO, "info") \
    X(DA_SEV_WARNING, "warning") \
    X(DA_SEV_ERROR, "error")

#define DA_NODE_KIND_LIST(X) \
    X(DA_NODE_MODULE, "module") \
    X(DA_NODE_USB_DEVICE, "usb_device") \
    X(DA_NODE_PCI_DEVICE, "pci_device") \
    X(DA_NODE_DRIVER, "driver") \
    X(DA_NODE_SUBSYSTEM, "subsystem") \
    X(DA_NODE_KERNEL, "kernel")

#define DA_EDGE_KIND_LIST(X) \
    X(DA_EDGE_BINDS, "binds") \
    X(DA_EDGE_DEPENDS_ON, "depends_on") \
    X(DA_EDGE_MENTIONS, "mentions")

#define DA_INSTRUMENT_KIND_LIST(X) \
    X(DA_INSTR_ANALYZE, "analyze") \
    X(DA_INSTR_MOCK_ANALYZE, "mock_analyze") \
    X(DA_INSTR_ANALYZE_FILES, "analyze_files")

#define DA_SEVERITY_LEVEL_LIST(X) \
    X(DA_SEV_INFO, "info") \
    X(DA_SEV_WARNING, "warn") \
    X(DA_SEV_ERROR, "error")

/* Vector/ownership plumbing used by da_snapshot and friends. */
#define DA_VEC_ENSURE(vec, len, cap, type)                                  \
    do {                                                                    \
        if ((len) == (cap)) {                                               \
            (cap) = (cap) ? (cap) * 2 : 8;                                  \
            (vec) = da_xrealloc((vec), (cap) * sizeof(type));               \
        }                                                                   \
    } while (0)

#define DA_VEC_PUSH(vec, len, cap, type, value)                             \
    do {                                                                    \
        DA_VEC_ENSURE((vec), (len), (cap), type);                           \
        (vec)[(len)++] = (value);                                           \
    } while (0)

#define DA_STRDUP_OR(value, fallback) \
    da_xstrdup((value) ? (value) : (fallback))

#define DA_FAIL_IF(cond, err, errsz, ...)                                   \
    do {                                                                    \
        if (cond) {                                                         \
            da_set_error((err), (errsz), __VA_ARGS__);                      \
            return -1;                                                      \
        }                                                                   \
    } while (0)

#endif /* DA_MACROS_H */

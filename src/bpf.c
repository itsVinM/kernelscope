#include "da_internal.h"

#include <errno.h>

/*
 * eBPF collector entry point.
 *
 * The loadable eBPF programs live in the ebpf/ C sources and are compiled by
 * build.rs when the `ebpf` feature is enabled. The collector owns the
 * libbpf skeletons and drains their ring buffers, re-emitting each event
 * through the same da_event stream as the sysfs/netlink collectors. This
 * keeps one ABI and one record/replay format for privileged and
 * unprivileged consumers alike.
 *
 * Without the feature the collector reports ENOTSUP; da_open() records the
 * error and the Rust engine surfaces it as a normal source status.
 */
int da_collect_ebpf(da_queue *q, uint32_t max_records) {
    (void)q;
    (void)max_records;
    errno = ENOTSUP;
    return -1;
}

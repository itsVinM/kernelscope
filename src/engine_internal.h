#ifndef DA_ENGINE_INTERNAL_H
#define DA_ENGINE_INTERNAL_H

#include "da_engine.h"

void da_snapshot_push_source(da_snapshot *snap, da_source_status item);
void da_snapshot_push_module(da_snapshot *snap, da_module_info item);
void da_snapshot_push_binding(da_snapshot *snap, da_driver_binding item);
void da_snapshot_push_log(da_snapshot *snap, da_log_record item);
void da_snapshot_push_finding(da_snapshot *snap, da_finding item);

int da_native_collect_source(da_analyzer *a, da_source_key key,
                             da_snapshot *snap, char *err, size_t errsz);
void da_native_cache_free(da_analyzer *a);

void da_log_event_vec_copy(da_log_event_vec *dst,
                           const da_log_event_vec *src);

#endif /* DA_ENGINE_INTERNAL_H */

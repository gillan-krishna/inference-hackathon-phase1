#ifndef TRACE_H
#define TRACE_H

#include <stddef.h>
#include <stdint.h>

/*
 * Compile-time gated, zero-allocation (R3/R9/R10 compliant) wall-clock tracer
 * and HDR latency histogram aggregator.
 *
 * - In `make release` (PROFILE_TRACE undefined): every hook compiles to a no-op
 *   with zero bytes and zero cycles of overhead.
 * - In `make release-trace` (-DPROFILE_TRACE): records lock-free per-worker
 *   spans into static BSS ring buffers and emits:
 *     1. Perfetto / Chrome Trace Event JSON (TRACE_OUT_FILE, drag into ui.perfetto.dev)
 *     2. Per-stage & per-model HDR latency summary JSON (TRACE_SUMMARY_FILE)
 */

typedef enum trace_stage {
    TRACE_STAGE_STARTUP_MANIFEST = 0,
    TRACE_STAGE_STARTUP_STORE,
    TRACE_STAGE_STARTUP_MODEL_LOAD,
    TRACE_STAGE_STARTUP_MODEL_COMPILE,
    TRACE_STAGE_EPOLL_WAIT,
    TRACE_STAGE_RX_RECVMMSG,
    TRACE_STAGE_RX_QUIC_H3,
    TRACE_STAGE_JSON_PARSE,
    TRACE_STAGE_STORE_HIT,
    TRACE_STAGE_STORE_PRECOMP,
    TRACE_STAGE_STORE_COLD_PREAD,
    TRACE_STAGE_GBDT_INFER,
    TRACE_STAGE_RESP_FORMAT,
    TRACE_STAGE_SINK_STAGE,
    TRACE_STAGE_SINK_FLUSH,
    TRACE_STAGE_SINK_FUTEX_WAIT,
    TRACE_STAGE_SINK_WRITE_IO,
    TRACE_STAGE_SINK_WRITEV_IO,
    TRACE_STAGE_TX_FLUSH_DIRTY,
    TRACE_STAGE_TIMER_EXPIRE,
    TRACE_STAGE_REQ_TOTAL,
    TRACE_STAGE_COUNT
} trace_stage_t;

void trace_init(void);
void trace_register_thread(uint32_t slot_hint, const char *name);
uint64_t trace_now_ns(void);
void trace_record_span(trace_stage_t stage, uint64_t start_ns, uint64_t end_ns, uint32_t arg);
void trace_record_model(uint32_t model_idx, const char *model_name, size_t name_len,
                        uint64_t dur_ns);
void trace_record_model_key(const char *family, size_t family_len,
                            const char *version, size_t version_len,
                            uint64_t dur_ns);
void trace_dump(void);

#ifdef PROFILE_TRACE

#define TRACE_INIT() trace_init()
#define TRACE_REGISTER_THREAD(slot, name) trace_register_thread((slot), (name))
#define TRACE_BEGIN(var) uint64_t var = trace_now_ns()
#define TRACE_SAVE_U32(var, expr) uint32_t var = (uint32_t)(expr)
#define TRACE_END(stage, start_var, arg_u32) \
    trace_record_span((stage), (start_var), trace_now_ns(), (uint32_t)(arg_u32))
#define TRACE_END_AT(stage, start_var, end_ns, arg_u32) \
    trace_record_span((stage), (start_var), (end_ns), (uint32_t)(arg_u32))
#define TRACE_MODEL(idx, name_ptr, name_len, start_var) \
    trace_record_model((uint32_t)(idx), (name_ptr), (name_len), trace_now_ns() - (start_var))
#define TRACE_MODEL_KEY(fam, fam_len, ver, ver_len, start_var) \
    trace_record_model_key((fam), (fam_len), (ver), (ver_len), trace_now_ns() - (start_var))
#define TRACE_DUMP() trace_dump()

#else

#define TRACE_INIT() ((void)0)
#define TRACE_REGISTER_THREAD(slot, name) ((void)0)
#define TRACE_BEGIN(var) ((void)0)
#define TRACE_SAVE_U32(var, expr) ((void)0)
#define TRACE_END(stage, start_var, arg_u32) ((void)0)
#define TRACE_END_AT(stage, start_var, end_ns, arg_u32) ((void)0)
#define TRACE_MODEL(idx, name_ptr, name_len, start_var) ((void)0)
#define TRACE_MODEL_KEY(fam, fam_len, ver, ver_len, start_var) ((void)0)
#define TRACE_DUMP() ((void)0)

#endif /* PROFILE_TRACE */

#endif /* TRACE_H */

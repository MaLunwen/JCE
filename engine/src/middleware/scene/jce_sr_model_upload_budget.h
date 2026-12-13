/* Private render-owner upload admission. CPU measurements are not GPU fences. */
#ifndef JCE_SR_MODEL_UPLOAD_BUDGET_H
#define JCE_SR_MODEL_UPLOAD_BUDGET_H
#include <stdbool.h>
#include <stdint.h>

enum { SR_MODEL_UPLOAD_CANDIDATE_MAX = 3 };
#define SR_MODEL_UPLOAD_CANDIDATE_NS UINT64_C(1000000)
#define SR_MODEL_UPLOAD_CANDIDATE_BYTES UINT64_C(4194304)

typedef struct SrModelUploadBudget {
    uint32_t handoffs;
    uint64_t bytes, elapsed_ns;
    bool saturated;
} SrModelUploadBudget;

typedef struct SrModelLoadingStats {
    uint64_t attempts, admitted, deferred, handoffs;
    uint64_t upload_calls, upload_successes, upload_bytes;
    uint32_t last_report_frame;
    bool configured, enabled, candidate, reported, saturated;
} SrModelLoadingStats;

static inline uint64_t sr_model_upload_add(uint64_t a, uint64_t b, bool *saturated)
{
    if (UINT64_MAX - a < b) { *saturated = true; return UINT64_MAX; }
    return a + b;
}

static inline bool sr_model_upload_budget_allows(const SrModelUploadBudget *budget)
{
    return budget->handoffs < SR_MODEL_UPLOAD_CANDIDATE_MAX &&
        (!budget->handoffs || (budget->bytes < SR_MODEL_UPLOAD_CANDIDATE_BYTES &&
            budget->elapsed_ns < SR_MODEL_UPLOAD_CANDIDATE_NS));
}

/* An indivisible handoff may exceed either soft ceiling. Never begin another
 * one after that observation; zero-byte/zero-time jobs still consume count. */
static inline void sr_model_upload_budget_charge(SrModelUploadBudget *budget,
    uint64_t bytes, uint64_t begin, uint64_t end)
{
    ++budget->handoffs;
    budget->bytes = sr_model_upload_add(budget->bytes, bytes, &budget->saturated);
    if (end < begin) { budget->elapsed_ns = UINT64_MAX; budget->saturated = true; }
    else budget->elapsed_ns = sr_model_upload_add(budget->elapsed_ns,
        end - begin, &budget->saturated);
}

static inline void sr_model_loading_add(SrModelLoadingStats *stats,
    uint64_t *counter, uint64_t amount)
{
    if (stats->enabled) *counter = sr_model_upload_add(*counter, amount, &stats->saturated);
}
#endif

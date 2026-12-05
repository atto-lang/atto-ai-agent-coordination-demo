#ifndef ATTO_LLAMA_CPU_ADAPTER_H
#define ATTO_LLAMA_CPU_ADAPTER_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#define ATTO_LLAMA_NOEXCEPT noexcept
#else
#define ATTO_LLAMA_NOEXCEPT
#endif
/* Trusted in-process host ABI. Owner IDs are not credentials. Pointers must
 * be valid for the call; concurrent callers must not share output storage.
 * Calls serialize internally and may block. Use a dedicated worker.
 * After uncertain context creation or teardown, EXCEPTION is returned once;
 * subsequent operations return POISONED. Do not retry or unload; require
 * supervised process retirement. This intentionally retains resources. */
enum atto_llama_status {
    ATTO_LLAMA_OK = 0, ATTO_LLAMA_INVALID = 1, ATTO_LLAMA_CAPACITY = 2,
    ATTO_LLAMA_ENGINE = 3, ATTO_LLAMA_POISONED = 4, ATTO_LLAMA_EXCEPTION = 5
};
int atto_llama_load(const char*, uint32_t) ATTO_LLAMA_NOEXCEPT;
int atto_llama_open(uint64_t, uint64_t*) ATTO_LLAMA_NOEXCEPT;
int atto_llama_step(uint64_t, uint64_t, int32_t, int32_t*) ATTO_LLAMA_NOEXCEPT;
int atto_llama_close(uint64_t, uint64_t) ATTO_LLAMA_NOEXCEPT;
int atto_llama_shutdown(void) ATTO_LLAMA_NOEXCEPT;
#undef ATTO_LLAMA_NOEXCEPT
#ifdef __cplusplus
}
#endif
#endif

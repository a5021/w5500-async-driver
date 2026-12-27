/**
 * @file w5500_storage.h
 * @brief Internal check for caller-owned storage, shared by every *_init().
 *
 * Not installed. Size is checked first (W5500_ERR_NOMEM), then alignment
 * (W5500_ERR_PARAM). The caller has already rejected a NULL pointer.
 */
#ifndef W5500_STORAGE_H
#define W5500_STORAGE_H

#include <stddef.h>
#include <stdint.h>

#include "w5500.h"

static inline w5500_result_t w5500_storage_check(const void *mem,
                                                 size_t mem_size,
                                                 size_t need)
{
    if (mem_size < need) {
        return W5500_ERR_NOMEM;
    }
    if (((uintptr_t)mem & ((uintptr_t)W5500_CONTEXT_ALIGN - 1u)) != 0u) {
        return W5500_ERR_PARAM;
    }
    return W5500_OK;
}

#endif /* W5500_STORAGE_H */

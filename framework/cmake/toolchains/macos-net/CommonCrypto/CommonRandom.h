// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <stddef.h>
#include <stdint.h>
// The target macOS libSystem supplies this function.
int32_t CCRandomGenerateBytes(void *bytes, size_t byte_count);

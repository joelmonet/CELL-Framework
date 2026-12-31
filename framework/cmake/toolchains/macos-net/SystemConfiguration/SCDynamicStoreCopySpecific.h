// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <stddef.h>
typedef const struct __SCDynamicStore *SCDynamicStoreRef;
typedef const struct __CFDictionary *CFDictionaryRef;
CFDictionaryRef SCDynamicStoreCopyProxies(SCDynamicStoreRef store);
void CFRelease(const void *value);

/* SPDX-License-Identifier: MIT
 * WDK TLV allocator used by Glass (CentauriWifiScanTlv.cpp).
 */
#include <ntddk.h>
void *__cdecl operator new(size_t size, ULONG_PTR) noexcept {
    if (!size || size > 0x10000) return nullptr;
    return ExAllocatePool2(POOL_FLAG_NON_PAGED, size, 'sneC');
}
void __cdecl operator delete(void *p) noexcept {
    if (p) ExFreePoolWithTag(p, 'sneC');
}
void __cdecl operator delete[](void *p) noexcept { operator delete(p); }
void __cdecl operator delete[](void *p, size_t) noexcept { operator delete(p); }

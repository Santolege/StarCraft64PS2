#include <stdbool.h>
#include <kernel.h>

bool __atomic_test_and_set(volatile void* ptr, int memorder) {
    (void)memorder;
    int old_ie = DIntr();
    volatile unsigned char* p = (volatile unsigned char*)ptr;
    unsigned char prev = *p;
    *p = 1;
    if (old_ie) EIntr();
    return prev != 0;
}

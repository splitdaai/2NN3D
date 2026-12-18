/* The validator consumes a byte span, even when the storage has more bytes. */
#include "../src/core/utf8.h"
#include "test.h"

void test_utf8_run(void)
{
    static const uint8_t euro[] = {0xe2, 0x82, 0xac};
    static const uint8_t embedded_zero[] = {'a', 0, 'b'};
    static const uint8_t invalid_tail[] = {'a', 0, 0xff};

    test_check(utf8_is_valid(NULL, 0), "an empty span needs no storage");
    test_check(!utf8_is_valid(NULL, 1), "a nonempty span needs storage");
    test_check(utf8_is_valid(euro, sizeof(euro)), "the last scalar needs no terminator");
    test_check(!utf8_is_valid(euro, sizeof(euro) - 1), "ignore bytes beyond the span");
    test_check(utf8_is_valid(embedded_zero, sizeof(embedded_zero)), "zero is a valid scalar");
    test_check(!utf8_is_valid(invalid_tail, sizeof(invalid_tail)), "check bytes after zero");
}

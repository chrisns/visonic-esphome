// EXPECT: coroutine parameters: small plain values and pointers only
// A buffer passed by value would be copied into the coroutine frame.
#include "vc_coro.h"
struct Big { unsigned char bytes[64]; };
vcore::Task<unsigned> broken(Big big) { co_return big.bytes[0]; }
int main() { return 0; }

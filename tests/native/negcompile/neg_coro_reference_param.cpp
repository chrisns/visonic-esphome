// EXPECT: coroutine parameters: small plain values and pointers only
// A reference parameter: the caller's object can be gone when the coroutine runs on after a wait.
#include "vc_coro.h"
struct Big { unsigned char bytes[64]; };
vcore::Task<unsigned> broken(const Big &big) { co_return big.bytes[0]; }
int main() { return 0; }

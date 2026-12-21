// EXPECT: coroutine parameters: small plain values and pointers only
// The same rule for a top-level coroutine.
#include "vc_coro.h"
vcore::Root broken(unsigned &out) { out = 1; co_return; }
int main() { return 0; }

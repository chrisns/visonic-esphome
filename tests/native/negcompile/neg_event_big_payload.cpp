// EXPECT: an Event carries a small plain value
// An Event payload is copied into the waiting frame, so it must be small.
#include "vc_coro.h"
struct Big { unsigned char bytes[64]; };
vcore::Event<Big> broken;
int main() { return 0; }

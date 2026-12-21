// EXPECT: private
// Leave to reach a secret cannot be made by hand: only SecretGate::grant hands one out.
#include "vc_map.h"
vcore::SecretPass broken() { return vcore::SecretPass(); }
int main() { return 0; }

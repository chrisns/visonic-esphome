// EXPECT: private
// Only the Redactor may make a RedactedFrame.
#include "vc_log.h"
vcore::RedactedFrame broken() { return vcore::RedactedFrame(); }
int main() { return 0; }

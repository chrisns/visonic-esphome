// EXPECT: deleted
// Raw bytes offered to the log as a frame.
#include "vc_log.h"
void broken(vcore::Log &log, vcore::ByteView raw) { log.frame(vcore::LogLevel::kInfo, "rx", raw); }
int main() { return 0; }

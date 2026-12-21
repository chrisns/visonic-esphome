// EXPECT: transmit
// FLAGS: -DVCORE_OBSERVER=1
// Observer firmware has no transmit function to call.
#include "vc_ports.h"
vcore::Status broken(vcore::SerialPort &serial, vcore::ByteView bytes) { return serial.transmit(bytes); }
int main() { return 0; }

// The rule for changing baud (vc_ports.h, review finding 7): the rate changes only when
// transmit is drained, and tx_idle() says when that is. TxWire is the count every port
// keeps, so that the ESP32, the host build and these doubles agree on the moment.
#include "vc_ports.h"
#include "vt.h"
#include "vt_rig.h"
#include "vt_stubs.h"

using namespace vcore;

VT_TEST(a_byte_is_on_the_wire_for_ten_bit_times_at_the_rate_it_was_handed_over_at) {
  TxWire wire;
  VT_CHECK(wire.idle(0) && wire.free_at_us() == 0);
  wire.add(1000000, 12, 9600);  // 12 bytes at 9600 baud: 12,500 us
  VT_CHECK(wire.free_at_us() == 1012500 && !wire.idle(1000000) && !wire.idle(1012499) && wire.idle(1012500));
  wire.add(1005000, 4, 9600);  // handed over while the first is going out: it follows it
  VT_CHECK(wire.free_at_us() == 1012500 + 4167 && !wire.idle(1016666) && wire.idle(1016667));  // rounded up
  wire.add(2000000, 1, 38400);  // after a gap: counted from when it was handed over
  VT_CHECK(wire.free_at_us() == 2000261 && wire.idle(2000261) && !wire.idle(2000260));
  wire.add(2000261, 266, 38400);  // the longest frame at the high rate: 69.3 ms
  VT_CHECK(wire.free_at_us() == 2000261 + 69271);
  const uint64_t before = wire.free_at_us();
  wire.add(2000300, 0, 38400);  // nothing handed over
  wire.add(2000300, 5, 0);      // no rate: no time
  VT_CHECK(wire.free_at_us() == before);
  wire.reset();
  VT_CHECK(wire.idle(0));
  wire.add(0xFFFFFFFF00ull, 250, 9600);  // far past 32 bits of microseconds (71 minutes)
  VT_CHECK(wire.free_at_us() == 0xFFFFFFFF00ull + 260417);
}

#if !VCORE_OBSERVER
VT_TEST(set_baud_is_refused_while_a_frame_is_still_on_the_wire) {
  vt::Rig rig;
  const uint8_t frame[12] = {0x0D, 0xB0, 0x00, 0x41, 0x0D, 0x12, 0x34, 0x01, 0xFF, 0x28, 0x43, 0x0A};
  VT_CHECK(rig.serial.tx_idle() && rig.serial.baud == 9600);
  VT_CHECK(rig.serial.transmit(ByteView(frame, sizeof(frame))) == Status::kOk);  // 12.5 ms at 9600
  // The natural mistake: change the rate as soon as the frame has been handed over.
  VT_CHECK(!rig.serial.tx_idle());
  VT_CHECK(rig.serial.set_baud(38400) == Status::kBusy);
  VT_CHECK(rig.serial.baud == 9600 && rig.serial.baud_changes == 0 && rig.serial.baud_refused == 1);
  VT_CHECK(rig.serial.set_baud(9600) == Status::kOk && rig.serial.baud_changes == 0);  // the rate it has: nothing to do
  rig.clock.now += 12;
  VT_CHECK(!rig.serial.tx_idle() && rig.serial.set_baud(38400) == Status::kBusy && rig.serial.baud == 9600);
  rig.clock.now += 1;  // 13 ms: the last bit left at 12.5
  VT_CHECK(rig.serial.tx_idle() && rig.serial.tx_drained_at() == vt::Rig::kStart + 13);
  VT_CHECK(rig.serial.set_baud(38400) == Status::kOk && rig.serial.baud == 38400 && rig.serial.baud_changes == 1);
  VT_CHECK(rig.serial.baud_refused == 2);
  // At the new rate the same frame is gone four times sooner.
  VT_CHECK(rig.serial.transmit(ByteView(frame, sizeof(frame))) == Status::kOk);
  rig.clock.now += 3;
  VT_CHECK(!rig.serial.tx_idle() && rig.serial.set_baud(9600) == Status::kBusy);
  rig.clock.now += 1;
  VT_CHECK(rig.serial.tx_idle() && rig.serial.set_baud(9600) == Status::kOk && rig.serial.baud == 9600);
  // A rate no line has is refused for what it is, busy or not.
  VT_CHECK(rig.serial.transmit(ByteView(frame, 1)) == Status::kOk);
  VT_CHECK(rig.serial.set_baud(0) == Status::kBadArgument && rig.serial.baud == 9600);
}

VT_TEST(a_transmit_that_was_refused_puts_nothing_on_the_wire) {
  vt::Rig rig;
  const uint8_t frame[4] = {0x0D, 0x02, 0x43, 0x0A};
  rig.serial.refuse_tx = 1;
  VT_CHECK(rig.serial.transmit(ByteView(frame, sizeof(frame))) == Status::kBusy && rig.serial.tx_idle());
  rig.serial.link_up = false;
  VT_CHECK(rig.serial.transmit(ByteView(frame, sizeof(frame))) == Status::kLinkDown && rig.serial.tx_idle());
  VT_CHECK(rig.serial.set_baud(38400) == Status::kOk);
}
#else
VT_TEST(an_observer_never_sends_so_its_line_is_always_drained) {
  vt::Rig rig;
  VT_CHECK(rig.serial.tx_idle() && rig.serial.set_baud(38400) == Status::kOk && rig.serial.baud == 38400);
}
#endif

namespace {

// A port that was written before the rule: it does not say when it is drained.
class OldPort final : public SerialPort {
 public:
  Status set_baud(uint32_t) override { return Status::kOk; }
#if !VCORE_OBSERVER
  Status transmit(ByteView) override { return Status::kOk; }
#endif
};

}  // namespace

VT_TEST(a_port_that_does_not_say_is_never_idle) {
  OldPort port;
  SerialPort &serial = port;
  VT_CHECK(!serial.tx_idle());
}

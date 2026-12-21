// The TCP client interface (vcore::TcpClient) against the scripted link: what the core may
// count on from any adapter. Events never arrive inside a call, a full link takes part of
// a send, a close of our own is final and silent, and after any close a new connect works.
// The consumer is the self-test's echo run, the only user of TCP events until Phase 4.
#include "vc_selftest.h"
#include "vt.h"
#include "vt_rig.h"

using namespace vcore;

namespace {

const char kHost[] = "127.0.0.1";

}  // namespace

VT_TEST(tcp_echo_runs_through_the_core_and_closes_its_own_link) {
  vt::Rig rig;
  SelfTest &test = rig.core.self_test();
  VT_CHECK(test.start_echo(kHost, 5001, 3000) == Status::kOk);
  // Nothing has happened inside the call: no event, no byte.
  VT_CHECK(test.echo_state() == SelfTest::EchoState::kConnecting && rig.core.stats().tcp_events == 0);
  VT_CHECK(rig.tcp.connects == 1 && rig.tcp.last_port == 5001 && rig.tcp.sent_bytes == 0);
  VT_CHECK(test.start_echo(kHost, 5001, 10) == Status::kBusy);  // one run at a time
  rig.run();
  const SelfTest::EchoStats &echo = test.echo();
  VT_CHECK(test.echo_state() == SelfTest::EchoState::kDone && echo.last == Status::kOk);
  VT_CHECK(echo.sent == 3000 && echo.received == 3000 && echo.mismatched == 0 && echo.short_sends == 0);
  VT_CHECK(echo.connected == 1 && echo.closed == 0);  // our own close: no closed event came back
  VT_CHECK(rig.tcp.closes == 1 && rig.tcp.idle() && rig.tcp.sent_bytes == 3000);
  VT_CHECK(rig.core.stats().tcp_events == rig.tcp.events && rig.core.stats().reentered == 0);
  vt::check_at_rest(rig);
}

VT_TEST(tcp_full_link_takes_part_of_a_send_and_the_rest_goes_later) {
  vt::Rig rig;
  SelfTest &test = rig.core.self_test();
  rig.tcp.window = 300;  // room for a little more than one chunk
  VT_CHECK(test.start_echo(kHost, 5001, 2000) == Status::kOk);
  rig.run_cadence(vt::Rig::kStart + 160);
  // The link took what it had room for and no more. Nothing was lost and nothing was sent twice.
  VT_CHECK(test.echo_state() == SelfTest::EchoState::kRunning);
  VT_CHECK(test.echo().sent == 300 && test.echo().received == 300 && test.echo().short_sends >= 1);
  const uint32_t refusals_before = test.echo().short_sends;
  // Room appears a little at a time: the run goes on from where it stopped.
  for (int round = 0; round < 40 && test.echo_state() == SelfTest::EchoState::kRunning; round++) {
    rig.tcp.window += 77;
    rig.run_cadence(rig.clock.now + 32);
  }
  VT_CHECK(test.echo_state() == SelfTest::EchoState::kDone && test.echo().last == Status::kOk);
  VT_CHECK(test.echo().sent == 2000 && test.echo().received == 2000 && test.echo().mismatched == 0);
  VT_CHECK(test.echo().short_sends > refusals_before && rig.tcp.short_sends == test.echo().short_sends);
  VT_CHECK(rig.core.stats().over_budget == 0);
}

VT_TEST(tcp_connect_that_fails_is_a_closed_event_and_the_next_connect_works) {
  vt::Rig rig;
  SelfTest &test = rig.core.self_test();
  rig.tcp.connect_fails = true;
  rig.tcp.connect_ms = 400;
  VT_CHECK(test.start_echo(kHost, 5001, 100) == Status::kOk);  // the call itself cannot know yet
  rig.run_cadence(vt::Rig::kStart + 384);
  VT_CHECK(test.echo_state() == SelfTest::EchoState::kConnecting && test.echo().closed == 0);
  rig.run();
  VT_CHECK(test.echo_state() == SelfTest::EchoState::kFailed && test.echo().last == Status::kLinkDown);
  VT_CHECK(test.echo().closed == 1 && test.echo().connected == 0 && test.echo().sent == 0 && rig.tcp.idle());
  // Reconnect: the same client, a new connection.
  VT_CHECK(test.start_echo(kHost, 5002, 100) == Status::kOk);
  rig.run();
  VT_CHECK(test.echo_state() == SelfTest::EchoState::kDone && test.echo().received == 100);
  VT_CHECK(rig.tcp.connects == 2 && rig.tcp.last_port == 5002 && test.echo().connected == 1 && test.echo().closed == 1);
  vt::check_at_rest(rig);
}

VT_TEST(tcp_far_end_closing_ends_the_run_and_a_new_one_can_start) {
  vt::Rig rig;
  SelfTest &test = rig.core.self_test();
  rig.tcp.window = 500;  // the run cannot finish before the far end goes
  VT_CHECK(test.start_echo(kHost, 5001, 2000) == Status::kOk);
  rig.tcp.peer_close_at(vt::Rig::kStart + 200);
  rig.run();
  VT_CHECK(test.echo_state() == SelfTest::EchoState::kFailed && test.echo().last == Status::kLinkDown);
  VT_CHECK(test.echo().closed == 1 && test.echo().received == 500 && rig.tcp.idle());
  VT_CHECK(rig.tcp.closes == 0);  // the far end closed it, we did not
  // A send on a link that is gone is refused, not lost in silence.
  const uint8_t byte[1] = {1};
  VT_CHECK(rig.tcp.send(ByteView(byte, 1)).status == Status::kLinkDown);
  rig.tcp.window = vt::ScriptedTcp::kUnlimited;
  VT_CHECK(test.start_echo(kHost, 5001, 600) == Status::kOk);
  rig.run();
  VT_CHECK(test.echo_state() == SelfTest::EchoState::kDone && test.echo().received == 600 && test.echo().mismatched == 0);
  vt::check_at_rest(rig);
}

VT_TEST(tcp_close_of_our_own_is_final_and_silent) {
  vt::Rig rig;
  SelfTest &test = rig.core.self_test();
  rig.tcp.echo_delay_ms = 300;  // the echo is still on its way when we close
  VT_CHECK(test.start_echo(kHost, 5001, 1000) == Status::kOk);
  rig.run_cadence(vt::Rig::kStart + 96);
  VT_CHECK(test.echo_state() == SelfTest::EchoState::kRunning && test.echo().sent == 1000 && test.echo().received == 0);
  const uint32_t events_before = rig.core.stats().tcp_events;
  test.stop_echo();
  test.stop_echo();  // twice is harmless
  VT_CHECK(test.echo_state() == SelfTest::EchoState::kFailed && test.echo().last == Status::kCancelled);
  rig.run_cadence(rig.clock.now + 1000);
  // Not one event after the close: no data from the old link, no closed event.
  VT_CHECK(rig.core.stats().tcp_events == events_before && test.echo().received == 0 && test.echo().closed == 0);
  VT_CHECK(rig.tcp.closes == 1 && rig.tcp.idle());
  rig.tcp.echo_delay_ms = 5;
  VT_CHECK(test.start_echo(kHost, 5001, 50) == Status::kOk);
  rig.run();
  // The new run gets its own bytes and nothing left over from the old one.
  VT_CHECK(test.echo_state() == SelfTest::EchoState::kDone && test.echo().received == 50 && test.echo().mismatched == 0);
  vt::check_at_rest(rig);
}

VT_TEST(tcp_closing_while_the_connect_is_still_being_made_gives_no_event) {
  vt::Rig rig;
  SelfTest &test = rig.core.self_test();
  rig.tcp.connect_ms = 500;
  VT_CHECK(test.start_echo(kHost, 5001, 10) == Status::kOk);
  rig.run_cadence(vt::Rig::kStart + 96);
  test.stop_echo();
  rig.run_cadence(rig.clock.now + 1000);
  VT_CHECK(rig.core.stats().tcp_events == 0 && test.echo().connected == 0 && rig.tcp.idle());
  vt::check_at_rest(rig);
}

VT_TEST(tcp_stub_has_one_connection_and_refuses_nonsense) {
  vt::VirtualClock clock;
  vt::ScriptedTcp tcp(clock);
  const uint8_t byte[1] = {7};
  VT_CHECK(tcp.send(ByteView(byte, 1)).status == Status::kLinkDown);  // no link yet
  VT_CHECK(tcp.connect(nullptr, 5001) == Status::kBadArgument && tcp.connect(kHost, 0) == Status::kBadArgument);
  VT_CHECK(tcp.connect(kHost, 5001) == Status::kOk);
  VT_CHECK(tcp.connect(kHost, 5001) == Status::kBusy && tcp.refused == 1);  // while it is being made
  VT_CHECK(tcp.send(ByteView(byte, 1)).status == Status::kLinkDown);        // not up yet
  tcp.close();
  tcp.close();  // nothing to close: not counted
  VT_CHECK(tcp.closes == 1 && tcp.idle());
  VT_CHECK(tcp.connect(kHost, 5001) == Status::kOk && tcp.connects == 2);
}

VT_TEST(a_refused_echo_start_says_why_and_leaves_no_run) {
  vt::Rig rig;
  SelfTest &test = rig.core.self_test();
  VT_CHECK(test.start_echo(kHost, 5001, 0) == Status::kBadArgument);
  VT_CHECK(test.start_echo(kHost, 0, 10) == Status::kBadArgument);  // the client refused the port
  VT_CHECK(test.echo_state() == SelfTest::EchoState::kFailed && test.echo().last == Status::kBadArgument);
  VT_CHECK(rig.tcp.idle() && rig.tcp.connects == 0);
  vt::check_at_rest(rig);
}

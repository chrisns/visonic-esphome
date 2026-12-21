#pragma once
// TapObserver: Phase 3a, observer mode. It hears both directions of a line on which another
// master talks to the panel, decodes what the panel says into a PanelState, and writes
// nothing (in an observer build there is no transmit function to call).
//
// The decoder's gates depend on the master's mode (pyvisonic decodes a status frame only in a
// running mode, and reads the EPROM only in its download), so the observer keeps a shadow of
// the tapped master's mode, worked out from the frames that master writes:
//
//   a login (24) after the panel has described itself (3C)   the start-up download begins
//   the EXIT (0F) after every block of the download arrived  the download is done: zones are built
//   the panel's keep-alive (AB 03) in Standard Plus          PowerLink
//   a set-baud write (B0 00 41)                              the line moves to 38400, 650 ms later
//   an image request (AD 0B)                                 a capture of that zone is expected
//   no valid frame for 5 s after the line was opened         the master probes the other rate
//
// The observer may also meet a master that does not start the way above: one that was
// already running when the tap started (an ESP reboot under a live master), or one that
// restarts without a new download (a master that kept the panel's memory). Either way the
// shadow is left at PAUSED or STARTING, and the steps above never fire. Then the master's
// own traffic shows its mode, as pyvisonic writes it only past its download:
//
//   the master's keep-alive (AB 03) or enrol (AB 0A)         Standard Plus
//   that keep-alive within kTapAliveAnswerMs of the panel's  PowerLink: the master answers the
//                                                            panel's keep-alive, which pyvisonic
//                                                            does only in PowerLink or Standard
//                                                            Plus (and the panel sends it only
//                                                            to an enrolled master)
//
// A master in Standard mode writes neither, and its shadow stays at STARTING.
//
// Several things pyvisonic reports are about its own sequencer, not the panel (start-up
// success, a download that timed out). The shadow raises them where the tapped master's
// frames show that they happened. docs/design/panel-state-interface.md lists them.

#include <cstddef>
#include <cstdint>

#include "vc_bytes.h"
#include "vc_decode.h"
#include "vc_line.h"
#include "vc_panel_reader.h"
#include "vc_panel_state.h"
#include "vc_ports.h"
#include "vc_time.h"

namespace vcore {

// Baud probe: how long the master waits for a valid frame at one rate (D1-3.6.5), and how
// many rates it tries in one probe (four: the saved one, the other, and both again).
inline constexpr ms_t kBaudProbeMs = 5000;
inline constexpr unsigned kBaudProbeTries = 4;
// The tapped master's own timers, as pyvisonic counts them on its 1 s tick (D1 section 3):
// the start-up success comes a tick after a running mode is reached; the download is built a
// tick after its last block; PowerLink is lost after 100 ticks with no keep-alive and no B0
// frame (py_const.py:109); the panel is silent after 240 s with no byte (py_const.py:127);
// the watchdog runs out after 120 ticks with nothing that resets it (py_const.py:77).
inline constexpr ms_t kTapTickMs = 1000;
inline constexpr ms_t kTapPowerlinkLostMs = 100500;
inline constexpr ms_t kTapSilentMs = 240500;
inline constexpr ms_t kTapWatchdogMs = 119000;
// The download is built when the tapped master writes its EXIT; if that EXIT does not come
// this long after the last block, it is built anyway (pyvisonic builds it on a tick).
inline constexpr ms_t kTapFinishMs = 3000;
// A probe request after the tapped master has written nothing for this long is a restart
// (the end of flood recovery). In Standard mode the same request is a routine status read.
inline constexpr ms_t kTapRestartQuietMs = 30000;
// The master's keep-alive this soon after the panel's is its answer to it.
// pyvisonic queues its keep-alive when the panel's arrives (py_visonic_message_handling.py:
// 724-738); MO-02 has it 150 ms later, after the ACK.
inline constexpr ms_t kTapAliveAnswerMs = 1000;

class TapObserver final : private PanelReadSink {
 public:
  TapObserver(PanelState &state, PanelDecoder &decoder, SerialPort &serial) : st_(state), dec_(decoder), serial_(serial) {}

  // The tapped master was started with this stored rate.
  void start(ms_t now, uint32_t saved_baud);
  void stop(ms_t now);
  // Bytes heard on the line, by direction.
  void on_bytes(Dir dir, ByteView bytes, ms_t now);
  void tick(ms_t now);
  bool next_wake(ms_t *out) const;

  uint32_t baud() const { return baud_; }
  MasterMode mode() const { return st_.mode(); }

 private:
  void on_read(const PanelReadEvent &event) override;
  void panel_frame(const PanelReadEvent &event);
  void master_frame(ByteView frame);
  void set_rate(uint32_t baud);
  void enter(MasterMode mode);
  void push(DecodeEventKind kind);
  void problem(LinkProblem what);
  void restart();
  void finish();
  void join_running(bool powerlink);  // the shadow is PAUSED or STARTING and the master is past its download

  PanelState &st_;
  PanelDecoder &dec_;
  SerialPort &serial_;
  PanelReader from_panel_;
  PanelReader from_master_;
  Dir reading_ = Dir::kFromPanel;
  ms_t now_ = 0;

  bool running_ = false;
  bool down_ = false;            // the tapped master has closed its port after a problem
  uint32_t baud_ = 0;
  uint32_t saved_baud_ = 0;
  ms_t opened_at_ = 0;
  bool valid_at_rate_ = false;
  bool probing_ = false;
  unsigned probe_tries_ = 0;     // probe requests seen in this probe
  bool baud_pending_ = false;
  ms_t baud_at_ = 0;
  bool details_since_exit_ = false;
  bool finish_pending_ = false;  // the download is complete and not yet built
  ms_t finish_at_ = 0;
  bool startup_done_ = false;
  ms_t mode_at_ = 0;             // when the running mode was entered
  bool status_in_mode_ = false;  // a panel state was decoded since then
  ms_t last_rx_ = 0;             // the last byte from the panel
  ms_t watchdog_at_ = 0;         // the last thing that reset the tapped master's watchdog
  ms_t powerlink_at_ = 0;        // the last AB 03 or B0 from the panel
  uint8_t last_command_ = 0;     // the type of the master's last frame that is not an ACK
  ms_t last_tx_ = 0;             // the master's last frame
  bool panel_alive_seen_ = false;  // the panel's keep-alive since the last restart, and when
  ms_t panel_alive_at_ = 0;
};

}  // namespace vcore

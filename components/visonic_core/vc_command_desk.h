#pragma once
// The command desk: the one function every arm, disarm, bypass, mute, panic, siren and
// capture request goes through, tagged with its origin (safety rule S7, gate G-N01).
//
// judge_command() is the gate check as a pure function: the allow flags of the origin, the
// change of mode while armed, the arguments, and the readiness of the line. CommandDesk
// calls it, hands what passes to the panel model, and tells one listener about every
// command that entered, once, with how it ended. The Home Assistant surface is that
// listener (`Last command`, `command_failed`). The cloud role of Phase 4 submits through
// the same desk with Origin::kCloud.
//
// Gates: docs/design/safety-gates.md G-H01 to G-H06, G-N01 to G-N03, G-N23, G-N24, and the
// cloud's G-C05 and G-C25 as far as they are about the command and not the frame.

#include <cstddef>
#include <cstdint>

#include "vc_ops.h"
#include "vc_panel_model.h"

namespace vcore {

// The allow flags as compiled (yaml-schema.md 3.4 and 3.5). All off unless the YAML says.
struct CommandFlags {
  bool ha_arm = false;
  bool ha_disarm = false;
  bool ha_bypass = false;
  bool ha_mute = false;
  bool ha_panic = false;
  bool ha_siren = false;
  bool ha_capture = false;
  bool cloud_arm = false;   // arm and disarm, and so a change of mode while armed
  bool cloud_mute = false;  // G-C25: never rides on cloud_arm
  // Apple Home and the board's own page (G-N26): flags of their own, never Home Assistant's.
  // Neither may sound an alarm: there is no panic and no siren here to allow.
  struct Direct {
    bool arm = false;
    bool disarm = false;
    bool bypass = false;
    bool mute = false;
    bool capture = false;
  };
  Direct home{};
  Direct web{};
};

// Is the panel armed, for gate G-N24? Armed, arming, in an entry delay or sounding counts.
// So does a state the firmware cannot vouch for: unknown, a line that is down, user test.
// Disarmed counts as disarmed, and so do installer and downloading while our own session is
// open: S3 let that session start only from a positive disarmed (ha-surface.md 4.2 rule 3).
bool counts_as_armed(const PanelView &view);

bool is_arm(Command command);

// The verdict for one command, before anything is sent. kOk means "may go to the line".
Outcome judge_command(const CommandRequest &request, const CommandFlags &flags, const PanelView &view);

class CommandListener {
 public:
  // Called once for every command that entered the desk: at once when it was refused, or
  // when the panel model completed it.
  virtual void on_command(const CommandRequest &request, Outcome outcome) = 0;

 protected:
  ~CommandListener() = default;
};

class CommandDesk {
 public:
  static constexpr size_t kPending = 8;
  // How long a bypass waits for the panel to say again that it is disarmed. Under the 10 s
  // that Apple Home shows a command as taken (hm_home.h).
  static constexpr ms_t kStateWaitMs = 8000;

  CommandDesk(PanelModel &model, const CommandFlags &flags) : model_(model), flags_(flags) {}

  void set_listener(CommandListener *listener) { listener_ = listener; }
  const CommandFlags &flags() const { return flags_; }

  // Returns the ticket of the command in hand, or 0 when it was refused at once. Then
  // `refused` says why, the listener has been told, and `done` is never called. Otherwise
  // `done` is called once, later, after the listener.
  Ticket submit(const CommandRequest &request, CommandDone done, Outcome *refused);

  // Once per loop pass, after the model's view was refreshed. A bypass that waits for a fresh
  // state goes to the panel here, or is refused.
  void tick(ms_t now);

  // Commands in hand.
  size_t pending() const;

 private:
  struct Entry {
    Ticket ticket = 0;  // what the caller holds
    Ticket model = 0;   // the model's own, 0 while the command waits for a fresh state
    CommandRequest request{};
    CommandDone done{};
    ms_t until = 0;     // the end of the wait, 0 until the first tick
  };
  // The tickets the desk gives out itself, to a command that waits: never one of the model's.
  static constexpr Ticket kWaitingMark = 0x80000000U;
  Entry *waiting_();
  static void completed_(void *ctx, Ticket ticket, Outcome outcome);
  void finish_(Ticket ticket, Outcome outcome);
  void end_(Entry &entry, Outcome outcome);
  void tell_(const CommandRequest &request, Outcome outcome);

  PanelModel &model_;
  CommandFlags flags_;
  CommandListener *listener_ = nullptr;
  Entry pending_[kPending]{};
  Ticket next_waiting_ = 0;
};

}  // namespace vcore

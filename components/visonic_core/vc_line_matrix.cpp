// The contention matrix (docs/design/line-scheduler.md section 11). New design: no Python oracle.
#include "vc_line_matrix.h"

namespace vcore {

namespace {

// Short names for the cells. Not one or two letters: the ESP32 toolchain defines macros of
// that length (register names), which a device build would then expand here.
constexpr Verdict Snd = Verdict::kSend, Dfr = Verdict::kDefer, Drp = Verdict::kDrop, Pre = Verdict::kPreempt, Ref = Verdict::kRefuse,
                  Nev = Verdict::kNever;

// Matrix A. Columns: master poll or sequence frame, Home Assistant command, cloud request,
// config request, image acknowledger between F4-07 and F4-10.
constexpr Verdict kA[kLineKinds][kSlotColumns] = {
    /* ACK     */ {Snd, Snd, Snd, Snd, Snd},
    /* IMG     */ {Dfr, Dfr, Dfr, Dfr, Nev},  // one image completes at a time; a new pair flushes the old F4-10
    /* M-BAUD  */ {Dfr, Dfr, Dfr, Dfr, Dfr},
    /* M-CMD   */ {Pre, Dfr, Pre, Pre, Dfr},  // behind another command: one at a time, a third is refused
    /* M-RST   */ {Snd, Pre, Pre, Pre, Dfr},  // behind the master's own sequence: class 2 while starting
    /* M-ENR   */ {Pre, Dfr, Pre, Pre, Dfr},
    /* M-PROBE */ {Dfr, Dfr, Nev, Nev, Nev},  // the cloud is paused, config refused, no image ack while starting
    /* M-URG   */ {Dfr, Dfr, Dfr, Dfr, Dfr},
    /* M-POLL  */ {Dfr, Dfr, Dfr, Dfr, Dfr},
    /* M-KA    */ {Nev, Nev, Nev, Nev, Nev},  // due only after 15 ticks with no send; the slot times out in 5 s
    /* M-REST  */ {Dfr, Dfr, Dfr, Dfr, Dfr},  // SEND only when its own slot has just been cleared by timeout
    /* C-A2    */ {Dfr, Dfr, Dfr, Dfr, Dfr},
    /* C-B0    */ {Dfr, Dfr, Dfr, Dfr, Dfr},
    /* C-IMG   */ {Dfr, Dfr, Dfr, Dfr, Dfr},
    /* C-ARM   */ {Dfr, Dfr, Dfr, Dfr, Dfr},
    /* C-WR    */ {Dfr, Dfr, Dfr, Dfr, Dfr},
    /* C-DL    */ {Dfr, Dfr, Dfr, Dfr, Dfr},
    /* Grn-RD    */ {Dfr, Dfr, Dfr, Nev, Dfr},  // the engine makes one attempt at a time
    /* Grn-WR    */ {Dfr, Dfr, Dfr, Nev, Dfr},
};

// Matrix B. Columns: Snd-CFG, Snd-CLD, IMAGE, M-DL, gap, hold, settle, FLOOD, DELAY, WAIT, NOLINK, STD.
constexpr Verdict kB[kLineKinds][kLineColumns] = {
    /* ACK     */ {Snd, Snd, Snd, Snd, Snd, Snd, Snd, Drp, Dfr, Drp, Snd, Snd},
    /* IMG     */ {Dfr, Dfr, Snd, Drp, Snd, Snd, Snd, Drp, Dfr, Drp, Drp, Snd},
    /* M-BAUD  */ {Dfr, Dfr, Dfr, Nev, Snd, Dfr, Snd, Ref, Dfr, Nev, Nev, Nev},
    /* M-CMD   */ {Dfr, Dfr, Snd, Ref, Snd, Dfr, Snd, Ref, Dfr, Snd, Ref, Snd},
    /* M-RST   */ {Dfr, Dfr, Snd, Snd, Snd, Snd, Dfr, Drp, Dfr, Nev, Snd, Snd},
    /* M-ENR   */ {Dfr, Dfr, Snd, Nev, Snd, Dfr, Snd, Drp, Dfr, Nev, Nev, Nev},
    /* M-PROBE */ {Nev, Nev, Snd, Nev, Snd, Snd, Snd, Nev, Dfr, Nev, Snd, Nev},
    /* M-URG   */ {Dfr, Dfr, Snd, Drp, Snd, Snd, Snd, Drp, Dfr, Nev, Nev, Snd},
    /* M-POLL  */ {Dfr, Dfr, Dfr, Drp, Snd, Snd, Snd, Drp, Dfr, Nev, Nev, Snd},
    /* M-KA    */ {Dfr, Dfr, Snd, Nev, Snd, Snd, Snd, Drp, Dfr, Nev, Nev, Snd},
    /* M-REST  */ {Dfr, Dfr, Snd, Nev, Snd, Dfr, Snd, Drp, Dfr, Nev, Nev, Snd},
    /* C-A2    */ {Dfr, Dfr, Snd, Drp, Snd, Dfr, Snd, Drp, Dfr, Drp, Drp, Snd},
    /* C-B0    */ {Dfr, Dfr, Dfr, Drp, Snd, Dfr, Snd, Drp, Dfr, Drp, Drp, Snd},
    /* C-IMG   */ {Dfr, Dfr, Snd, Drp, Snd, Dfr, Snd, Drp, Dfr, Drp, Drp, Snd},
    /* C-ARM   */ {Dfr, Dfr, Snd, Drp, Snd, Dfr, Snd, Drp, Dfr, Drp, Drp, Snd},
    /* C-WR    */ {Dfr, Dfr, Dfr, Drp, Snd, Dfr, Snd, Drp, Dfr, Drp, Drp, Snd},
    /* C-DL    */ {Drp, Snd, Drp, Drp, Drp, Drp, Drp, Drp, Dfr, Drp, Drp, Drp},
    /* Grn-RD    */ {Nev, Dfr, Ref, Ref, Dfr, Snd, Ref, Ref, Dfr, Ref, Ref, Ref},
    /* Grn-WR    */ {Nev, Dfr, Ref, Ref, Dfr, Snd, Ref, Ref, Dfr, Ref, Ref, Ref},
};

constexpr ModeVerdict Grn = ModeVerdict::kGrant, Ent = ModeVerdict::kEnter, MDf = ModeVerdict::kDefer, MDr = ModeVerdict::kDrop,
                      MRf = ModeVerdict::kRefuse, MPr = ModeVerdict::kPreempt, MNv = ModeVerdict::kNever;

// Matrix C. Columns: idle line, Snd-CFG, Snd-CLD, IMAGE, M-DL, AFTER, FLOOD, WAIT or NOLINK, STD, not safe.
constexpr ModeVerdict kC[kModeKinds][kModeColumns] = {
    /* config session  */ {Grn, MNv, MDf, MRf, MRf, MDf, MRf, MRf, MRf, MRf},
    /* cloud session   */ {Grn, MDf, MDr, MDr, MDr, MDf, MDr, MDr, MDr, MDr},
    /* image stream    */ {Ent, Ent, Ent, Ent, MNv, Ent, Ent, MDr, Ent, Ent},
    /* master download */ {Grn, MDf, MDf, MPr, MNv, MDf, MDf, MDf, Grn, MRf},
};

}  // namespace

Verdict matrix_a(LineKind kind, SlotColumn holder) {
  const size_t k = static_cast<size_t>(kind), h = static_cast<size_t>(holder);
  return k < kLineKinds && h < kSlotColumns ? kA[k][h] : Verdict::kNever;
}

Verdict matrix_b(LineKind kind, LineColumn column) {
  const size_t k = static_cast<size_t>(kind), c = static_cast<size_t>(column);
  return k < kLineKinds && c < kLineColumns ? kB[k][c] : Verdict::kNever;
}

ModeVerdict matrix_c(ModeKind kind, ModeColumn column) {
  const size_t k = static_cast<size_t>(kind), c = static_cast<size_t>(column);
  return k < kModeKinds && c < kModeColumns ? kC[k][c] : ModeVerdict::kNever;
}

int verdict_rank(Verdict verdict) {
  switch (verdict) {
    case Verdict::kNever:
      return 6;
    case Verdict::kRefuse:
      return 5;
    case Verdict::kDrop:
      return 4;
    case Verdict::kDefer:
      return 3;
    case Verdict::kPreempt:
      return 2;
    case Verdict::kSend:
      return 1;
  }
  return 6;
}

const char *line_kind_name(LineKind kind) {
  static const char *const kNames[kLineKinds] = {"ACK",   "IMG",  "M-BAUD", "M-CMD", "M-RST", "M-ENR", "M-PROBE",
                                                 "M-URG", "M-POLL", "M-KA", "M-REST", "C-A2",  "C-B0",  "C-IMG",
                                                 "C-ARM", "C-WR", "C-DL",   "G-RD",  "G-WR"};
  const size_t k = static_cast<size_t>(kind);
  return k < kLineKinds ? kNames[k] : "?";
}

const char *line_column_name(LineColumn column) {
  static const char *const kNames[kLineColumns] = {"S-CFG",       "S-CLD", "IMAGE", "M-DL", "AFTER-gap", "AFTER-hold",
                                                   "AFTER-settle", "FLOOD", "DELAY", "WAIT", "NOLINK",    "STD"};
  const size_t c = static_cast<size_t>(column);
  return c < kLineColumns ? kNames[c] : "?";
}

const char *verdict_name(Verdict verdict) {
  switch (verdict) {
    case Verdict::kSend:
      return "SEND";
    case Verdict::kDefer:
      return "DEFER";
    case Verdict::kDrop:
      return "DROP";
    case Verdict::kPreempt:
      return "PRE-EMPT";
    case Verdict::kRefuse:
      return "REFUSE";
    case Verdict::kNever:
      return "NEVER";
  }
  return "?";
}

const char *mode_verdict_name(ModeVerdict verdict) {
  switch (verdict) {
    case ModeVerdict::kGrant:
      return "GRANT";
    case ModeVerdict::kEnter:
      return "ENTER";
    case ModeVerdict::kDefer:
      return "DEFER";
    case ModeVerdict::kDrop:
      return "DROP";
    case ModeVerdict::kRefuse:
      return "REFUSE";
    case ModeVerdict::kPreempt:
      return "PRE-EMPT";
    case ModeVerdict::kNever:
      return "NEVER";
  }
  return "?";
}

}  // namespace vcore

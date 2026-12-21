#pragma once
// The contention matrix of the line scheduler (docs/design/line-scheduler.md section 11), as
// code. One function per matrix, one cell per pair. The scheduler asks these and nothing else
// when it decides whether a request may be written, must wait, is dropped or is refused.
// tests/native/test_line_matrix.cpp holds the same cells transcribed from the design, apart
// from this file, and drives the scheduler through every one.

#include <cstddef>
#include <cstdint>

namespace vcore {

// Request kinds: the rows of matrices A and B.
enum class LineKind : uint8_t {
  kAck,     // acknowledgement of a panel frame (class 2)
  kImg,     // image acknowledgement, F4-07 then F4-10 (class 3)
  kMBaud,   // master: the baud command (class 0)
  kMCmd,    // master: a Home Assistant command and the state request after it (class 1)
  kMRst,    // master: EXIT, STOP, INIT outside a download (class 2 while starting, else 4)
  kMEnr,    // master: ENROL (class 1)
  kMProbe,  // master: the boot probe and the state reads of a start (class 4)
  kMUrg,    // master: an urgent read (class 4)
  kMPoll,   // master: periodic B0 poll and the deferred state read (class 5)
  kMKa,     // master: keep-alive (class 5)
  kMRest,   // master: RESTORE, or STATUS outside PowerLink (class 5)
  kCA2,     // cloud: status read
  kCB0,     // cloud: B0 read
  kCImg,    // cloud: image request
  kCArm,    // cloud: arm, disarm or mute
  kCWr,     // cloud: B0 write or delete
  kCDl,     // cloud: a download request other than the login
  kGRd,     // config: session-less read
  kGWr,     // config: session-less write
  kCount,
};
const char *line_kind_name(LineKind kind);  // "ACK", "M-CMD", ... as the design writes them
inline constexpr size_t kLineKinds = static_cast<size_t>(LineKind::kCount);

// What the cell says.
enum class Verdict : uint8_t { kSend, kDefer, kDrop, kPreempt, kRefuse, kNever };
const char *verdict_name(Verdict verdict);

// Matrix A: who holds the slot.
enum class SlotColumn : uint8_t { kMaster, kCommand, kCloud, kConfig, kImagePair, kCount };
inline constexpr size_t kSlotColumns = static_cast<size_t>(SlotColumn::kCount);
Verdict matrix_a(LineKind kind, SlotColumn holder);

// Matrix B: a mode or a line state. AFTER is split into its three parts, because each row of
// the design names the one it means.
enum class LineColumn : uint8_t {
  kSCfg,         // session mode held by config
  kSCld,         // session mode held by the cloud
  kImage,        // image stream, until 15 s after its last F4 frame
  kMDl,          // master download
  kAfterGap,     // 10 s after a session: logins and session-less config requests
  kAfterHold,    // at most 10 s after a session: commands and cloud requests
  kAfterSettle,  // at most 30 s after a session: an installer reading is a retryable busy
  kFlood,        // flood silence
  kDelay,        // post-send delay or baud switch
  kWait,         // the restart wait
  kNoLink,       // the line is down
  kStd,          // Standard mode
  kCount,
};
inline constexpr size_t kLineColumns = static_cast<size_t>(LineColumn::kCount);
const char *line_column_name(LineColumn column);
Verdict matrix_b(LineKind kind, LineColumn column);

// The order in which cells that apply at once are combined: the most restrictive wins
// (section 11, "When more than one column applies").
int verdict_rank(Verdict verdict);

// Matrix C: a mode is asked for.
enum class ModeKind : uint8_t { kConfigSession, kCloudSession, kImageStream, kMasterDownload, kCount };
enum class ModeColumn : uint8_t { kIdle, kSCfg, kSCld, kImage, kMDl, kAfter, kFlood, kWaitOrNoLink, kStd, kNotSafe, kCount };
inline constexpr size_t kModeKinds = static_cast<size_t>(ModeKind::kCount);
inline constexpr size_t kModeColumns = static_cast<size_t>(ModeColumn::kCount);
enum class ModeVerdict : uint8_t { kGrant, kEnter, kDefer, kDrop, kRefuse, kPreempt, kNever };
const char *mode_verdict_name(ModeVerdict verdict);
ModeVerdict matrix_c(ModeKind kind, ModeColumn column);

}  // namespace vcore

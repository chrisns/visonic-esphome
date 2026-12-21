// Result, the fixed-capacity containers, and the small helpers in vc_ports.h and vc_log.h.
#include <cstring>

#include "vc_bytes.h"
#include "vc_log.h"
#include "vc_ports.h"
#include "vc_result.h"
#include "vt.h"
#include "vt_stubs.h"

using namespace vcore;

VT_TEST(status_names_are_distinct_and_complete) {
  const Status all[] = {Status::kOk,          Status::kTimeout, Status::kCancelled, Status::kNoMemory, Status::kQueueFull,
                        Status::kOverflow,    Status::kBadArgument, Status::kBusy,  Status::kLinkDown, Status::kRefused,
                        Status::kBlank,       Status::kCorrupt, Status::kOldVersion, Status::kFailed,
                        Status::kNoMap,       Status::kNotFound, Status::kSecret,    Status::kDeviceRecord,
                        Status::kBadValue,    Status::kNotSupported, Status::kMalformed, Status::kNoDecrypt};
  const size_t count = sizeof(all) / sizeof(all[0]);
  for (size_t i = 0; i < count; i++) {
    VT_CHECK(std::strcmp(status_name(all[i]), "?") != 0);
    for (size_t j = i + 1; j < count; j++)
      VT_CHECK(std::strcmp(status_name(all[i]), status_name(all[j])) != 0);
  }
  VT_CHECK(std::strcmp(status_name(Status::kOk), "ok") == 0);
  VT_CHECK(std::strcmp(status_name(static_cast<Status>(200)), "?") == 0);
}

VT_TEST(result_is_a_value_or_a_status) {
  Result<uint16_t> good = static_cast<uint16_t>(7);
  VT_CHECK(good.ok() && good.value == 7 && good.status == Status::kOk);
  Result<uint16_t> bad = Status::kTimeout;
  VT_CHECK(!bad.ok() && bad.status == Status::kTimeout && bad.value == 0);
  Result<const uint8_t *> pointer = Status::kBlank;
  VT_CHECK(!pointer.ok() && pointer.value == nullptr);
}

VT_TEST(byte_view_slices_without_running_off_the_end) {
  const uint8_t bytes[5] = {1, 2, 3, 4, 5};
  const ByteView all(bytes, sizeof(bytes));
  VT_CHECK(!all.empty() && all.size == 5 && all[4] == 5);
  VT_CHECK(all.first(2).size == 2 && all.first(2)[1] == 2);
  VT_CHECK(all.first(9).size == 5);
  VT_CHECK(all.skip(3).size == 2 && all.skip(3)[0] == 4);
  VT_CHECK(all.skip(5).empty() && all.skip(9).empty());
  VT_CHECK(all.equals(ByteView(bytes, 5)) && !all.equals(all.first(4)));
  VT_CHECK(ByteView().empty() && ByteView().equals(ByteView()));
}

VT_TEST(byte_buf_takes_all_or_nothing) {
  ByteBuf<4> buf;
  VT_CHECK(buf.empty() && buf.room() == 4 && ByteBuf<4>::kCapacity == 4);
  VT_CHECK(buf.push(9) == Status::kOk);
  const uint8_t two[2] = {8, 7};
  VT_CHECK(buf.append(ByteView(two, 2)) == Status::kOk && buf.size() == 3);
  VT_CHECK(buf.append(ByteView(two, 2)) == Status::kOverflow);  // would need 5
  VT_CHECK(buf.size() == 3 && buf[0] == 9 && buf[2] == 7);      // and nothing was taken
  VT_CHECK(buf.push(6) == Status::kOk && buf.full());
  VT_CHECK(buf.push(5) == Status::kOverflow && buf.size() == 4);
  VT_CHECK(buf.append(ByteView()) == Status::kOk);  // nothing always fits
  VT_CHECK(buf.view().size == 4 && buf.view()[3] == 6 && buf.data()[1] == 8);
  buf.consume(1);
  VT_CHECK(buf.size() == 3 && buf[0] == 8 && buf[2] == 6);
  buf.consume(7);
  VT_CHECK(buf.empty());
  buf.clear();
  VT_CHECK(buf.room() == 4);
}

VT_TEST(fixed_vec_keeps_order_and_refuses_when_full) {
  FixedVec<uint16_t, 3> list;
  VT_CHECK(list.empty() && !list.erase_at(0));
  VT_CHECK(list.push_back(10) == Status::kOk && list.push_back(20) == Status::kOk);
  VT_CHECK(list.push_back(30) == Status::kOk && list.full());
  VT_CHECK(list.push_back(40) == Status::kQueueFull && list.size() == 3);
  VT_CHECK(list.erase_at(1) && list.size() == 2 && list[0] == 10 && list[1] == 30);
  VT_CHECK(!list.erase_at(2));
  uint32_t sum = 0;
  for (uint16_t item : list)
    sum += item;
  VT_CHECK(sum == 40);
  list.clear();
  VT_CHECK(list.empty() && list.begin() == list.end());
}

VT_TEST(ring_is_first_in_first_out_and_wraps) {
  Ring<uint8_t, 3> ring;
  uint8_t out = 0;
  VT_CHECK(ring.empty() && !ring.pop(&out));
  for (uint8_t round = 0; round < 5; round++) {  // more rounds than slots, so the indexes wrap
    VT_CHECK(ring.push(static_cast<uint8_t>(round)) == Status::kOk);
    VT_CHECK(ring.push(static_cast<uint8_t>(round + 100)) == Status::kOk);
    VT_CHECK(ring.front() == round && ring.size() == 2 && ring.room() == 1);
    VT_CHECK(ring.pop(&out) && out == round);
    VT_CHECK(ring.pop(&out) && out == round + 100);
  }
  VT_CHECK(ring.push(1) == Status::kOk && ring.push(2) == Status::kOk && ring.push(3) == Status::kOk);
  VT_CHECK(ring.full() && ring.push(4) == Status::kQueueFull);
  VT_CHECK(ring.pop(&out) && out == 1);  // the refused item did not displace anything
  ring.clear();
  VT_CHECK(ring.empty());
}

VT_TEST(random_between_stays_in_range) {
  vt::SeqRandom random;
  bool low = false, high = false;
  for (int i = 0; i < 2000; i++) {
    const uint32_t value = random.between(3, 6);
    VT_CHECK(value >= 3 && value <= 6);
    low = low || value == 3;
    high = high || value == 6;
  }
  VT_CHECK(low && high);  // both ends are reachable
  VT_CHECK(random.between(9, 9) == 9 && random.between(9, 2) == 9);
  random.use_fixed = true;
  random.fixed = 0xFFFFFFFFu;
  VT_CHECK(random.between(0, UINT32_MAX) == 0xFFFFFFFFu);
  VT_CHECK(random.between(10, 19) == 10 + 0xFFFFFFFFu % 10);
  vt::SeqRandom a(42), b(42);
  for (int i = 0; i < 16; i++)
    VT_CHECK(a.next_u32() == b.next_u32());  // the same seed gives the same sequence
}

VT_TEST(loopback_guard_accepts_127_and_nothing_else) {
  VT_CHECK(is_loopback_ipv4("127.0.0.1"));
  VT_CHECK(is_loopback_ipv4("127.255.255.254"));
  VT_CHECK(is_loopback_ipv4("127.0.0.53"));
  const char *refused[] = {"",          "localhost",   "128.0.0.1",   "192.168.0.10", "10.0.0.1",    "0.0.0.0",
                           "127.0.0",   "127.0.0.1.5", "127.0.0.256", "127..0.1",     "127.0.0.1 ",  " 127.0.0.1",
                           "127.0.0.1:80", "::1",      "1270.0.0.1",  "127.0.0.x",    "0127.0.0.1",  "127.0.0.",
                           "2130706433", "127.1"};
  for (const char *address : refused)
    VT_CHECK(!is_loopback_ipv4(address));
  VT_CHECK(!is_loopback_ipv4(nullptr));
}

static int g_ended = 0;
static void count_end(void *ctx) { *static_cast<int *>(ctx) += 1; }

VT_TEST(lease_ends_exactly_once_and_moves) {
  const uint8_t bytes[3] = {1, 2, 3};
  g_ended = 0;
  {
    Lease empty;
    VT_CHECK(!empty.active() && empty.bytes().empty());
  }
  {
    Lease loan(ByteView(bytes, 3), &count_end, &g_ended);
    VT_CHECK(loan.active() && loan.bytes().size == 3);
    Lease moved(std::move(loan));
    VT_CHECK(!loan.active() && loan.bytes().empty());  // NOLINT: looking at a moved-from object on purpose
    VT_CHECK(moved.active() && moved.bytes().data == bytes && g_ended == 0);
    Lease other(ByteView(bytes, 1), &count_end, &g_ended);
    other = std::move(moved);  // the loan `other` held ends here
    VT_CHECK(g_ended == 1 && other.bytes().size == 3);
    other.end();
    other.end();  // a second end() does nothing
    VT_CHECK(g_ended == 2 && !other.active());
  }
  VT_CHECK(g_ended == 2);  // destructors of ended and moved-from leases stay quiet
  {
    Lease untracked{ByteView(bytes, 2)};
    VT_CHECK(untracked.active());
  }
  HttpsRequest request;
  request.head = Lease(ByteView(bytes, 3), &count_end, &g_ended);
  HttpsRequest taken = std::move(request);
  VT_CHECK(!request.head.active() && taken.head.active() && g_ended == 2);  // NOLINT: moved-from on purpose
  taken = HttpsRequest{};
  VT_CHECK(g_ended == 3);
}

VT_TEST(log_takes_frames_only_in_redacted_form) {
  vt::RecordingLog log;
  Log &iface = log;
  iface.text(LogLevel::kInfo, "started");
  iface.number(LogLevel::kDebug, "steps", 7);
  const RedactedFrame shape = Redactor::length_only(266);
  VT_CHECK(shape.frame_size() == 266 && shape.shown().empty());  // no payload byte survives
  iface.frame(LogLevel::kWarn, "rx", shape);
  VT_CHECK(log.lines[static_cast<size_t>(LogLevel::kInfo)] == 1 && log.lines[static_cast<size_t>(LogLevel::kDebug)] == 1);
  VT_CHECK(log.frames == 1 && log.last_frame_size == 266 && log.last_shown == 0 && log.last_number == 7);
  VT_CHECK(Redactor::length_only(100000).frame_size() == UINT16_MAX);
}

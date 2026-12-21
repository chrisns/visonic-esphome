#pragma once
// Fixed-capacity containers. Nothing here allocates and nothing grows: a full container
// says so. Contract: docs/design/core-contracts.md, "Memory".

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <type_traits>

#include "vc_result.h"

namespace vcore {

// Borrowed bytes: a pointer and a length. Whoever receives a ByteView may use it until
// it returns and must copy what it wants to keep.
struct ByteView {
  const uint8_t *data = nullptr;
  size_t size = 0;

  constexpr ByteView() = default;
  constexpr ByteView(const uint8_t *bytes, size_t count) : data(bytes), size(count) {}

  constexpr bool empty() const { return size == 0; }
  constexpr uint8_t operator[](size_t index) const { return data[index]; }

  // The first `count` bytes, or all of them when there are fewer.
  constexpr ByteView first(size_t count) const { return ByteView(data, count < size ? count : size); }
  // What is left after dropping `count` bytes from the front.
  constexpr ByteView skip(size_t count) const {
    return count < size ? ByteView(data + count, size - count) : ByteView();
  }
  bool equals(ByteView other) const {
    return size == other.size && (size == 0 || std::memcmp(data, other.data, size) == 0);
  }
};

// A byte buffer that holds up to N bytes.
template<size_t N> class ByteBuf {
 public:
  static_assert(N > 0 && N <= UINT16_MAX, "ByteBuf keeps its length in 16 bits");
  static constexpr size_t kCapacity = N;

  size_t size() const { return size_; }
  size_t room() const { return N - size_; }
  bool empty() const { return size_ == 0; }
  bool full() const { return size_ == N; }
  const uint8_t *data() const { return bytes_; }
  uint8_t operator[](size_t index) const { return bytes_[index]; }
  ByteView view() const { return ByteView(bytes_, size_); }

  void clear() { size_ = 0; }

  Status push(uint8_t byte) {
    if (size_ == N)
      return Status::kOverflow;
    bytes_[size_++] = byte;
    return Status::kOk;
  }

  // All of `bytes` or none of them.
  Status append(ByteView bytes) {
    if (bytes.size > room())
      return Status::kOverflow;
    if (bytes.size > 0)
      std::memcpy(bytes_ + size_, bytes.data, bytes.size);
    size_ = static_cast<uint16_t>(size_ + bytes.size);
    return Status::kOk;
  }

  // Drop `count` bytes from the front and move the rest down.
  void consume(size_t count) {
    if (count >= size_) {
      size_ = 0;
      return;
    }
    std::memmove(bytes_, bytes_ + count, size_ - count);
    size_ = static_cast<uint16_t>(size_ - count);
  }

 private:
  uint16_t size_ = 0;
  uint8_t bytes_[N];  // only the first size_ mean anything
};

// An ordered list of up to N small plain values.
template<typename T, size_t N> class FixedVec {
 public:
  static_assert(std::is_trivially_copyable_v<T>, "FixedVec holds plain values");
  static_assert(N > 0 && N <= UINT16_MAX, "FixedVec keeps its length in 16 bits");
  static constexpr size_t kCapacity = N;

  size_t size() const { return size_; }
  bool empty() const { return size_ == 0; }
  bool full() const { return size_ == N; }
  T &operator[](size_t index) { return items_[index]; }
  const T &operator[](size_t index) const { return items_[index]; }
  T *begin() { return items_; }
  T *end() { return items_ + size_; }
  const T *begin() const { return items_; }
  const T *end() const { return items_ + size_; }

  void clear() { size_ = 0; }

  Status push_back(const T &item) {
    if (size_ == N)
      return Status::kQueueFull;
    items_[size_++] = item;
    return Status::kOk;
  }

  // Remove the item at `index`, keeping the order of the rest. False when there is none.
  bool erase_at(size_t index) {
    if (index >= size_)
      return false;
    for (size_t i = index; i + 1 < size_; i++)
      items_[i] = items_[i + 1];
    size_--;
    return true;
  }

 private:
  uint16_t size_ = 0;
  T items_[N];
};

// A first-in first-out queue of up to N small plain values.
template<typename T, size_t N> class Ring {
 public:
  static_assert(std::is_trivially_copyable_v<T>, "Ring holds plain values");
  static_assert(N > 0 && N <= UINT16_MAX, "Ring keeps its counters in 16 bits");
  static constexpr size_t kCapacity = N;

  size_t size() const { return size_; }
  size_t room() const { return N - size_; }
  bool empty() const { return size_ == 0; }
  bool full() const { return size_ == N; }

  void clear() {
    head_ = 0;
    size_ = 0;
  }

  Status push(const T &item) {
    if (size_ == N)
      return Status::kQueueFull;
    items_[(head_ + size_) % N] = item;
    size_++;
    return Status::kOk;
  }

  // Take the oldest item. False when the ring is empty.
  bool pop(T *out) {
    if (size_ == 0)
      return false;
    *out = items_[head_];
    head_ = static_cast<uint16_t>((head_ + 1u) % N);
    size_--;
    return true;
  }

  // The oldest item, without taking it. Only when not empty.
  const T &front() const { return items_[head_]; }

 private:
  uint16_t head_ = 0;
  uint16_t size_ = 0;
  T items_[N];
};

}  // namespace vcore

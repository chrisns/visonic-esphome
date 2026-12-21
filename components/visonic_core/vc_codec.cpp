// Shared helpers of the codecs. Written fresh for this repo.
#include "vc_codec.h"

namespace vcore {

void ByteWriter::decimal(uint64_t value, unsigned width) {
  char digits[24];
  unsigned count = 0;
  do {
    digits[count++] = static_cast<char>('0' + value % 10);
    value /= 10;
  } while (value != 0 && count < sizeof(digits));
  while (count < width && count < sizeof(digits))
    digits[count++] = '0';
  while (count > 0)
    put(static_cast<uint8_t>(digits[--count]));
}

void ByteWriter::negative_decimal(int64_t value) {
  if (value < 0) {
    put('-');
    // The magnitude of the most negative value does not fit an int64_t, so go through unsigned.
    decimal(static_cast<uint64_t>(-(value + 1)) + 1u);
  } else {
    decimal(static_cast<uint64_t>(value));
  }
}

void ByteWriter::hex(ByteView bytes, bool upper) {
  const char *digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";
  for (size_t i = 0; i < bytes.size; i++) {
    put(static_cast<uint8_t>(digits[bytes.data[i] >> 4]));
    put(static_cast<uint8_t>(digits[bytes.data[i] & 0x0F]));
  }
}

void ByteWriter::hex16(uint16_t value, bool upper) {
  const uint8_t two[2] = {static_cast<uint8_t>(value >> 8), static_cast<uint8_t>(value & 0xFF)};
  hex(ByteView(two, 2), upper);
}

long find_bytes(ByteView haystack, ByteView needle, size_t from) {
  if (needle.size == 0)
    return from <= haystack.size ? static_cast<long>(from) : -1;
  if (needle.size > haystack.size)
    return -1;
  for (size_t i = from; i + needle.size <= haystack.size; i++) {
    if (std::memcmp(haystack.data + i, needle.data, needle.size) == 0)
      return static_cast<long>(i);
  }
  return -1;
}

}  // namespace vcore

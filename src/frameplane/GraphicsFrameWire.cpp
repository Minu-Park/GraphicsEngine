#include "frameplane/GraphicsFrameWire.h"

#include <cstring>
#include <limits>

namespace GraphicsFrameWire {
void WireWriter::u8(std::uint8_t value) { output_.push_back(value); }
void WireWriter::u16(std::uint16_t value) { for (unsigned i = 0; i < 2; ++i) u8(static_cast<std::uint8_t>(value >> (8 * i))); }
void WireWriter::u32(std::uint32_t value) { for (unsigned i = 0; i < 4; ++i) u8(static_cast<std::uint8_t>(value >> (8 * i))); }
void WireWriter::u64(std::uint64_t value) { for (unsigned i = 0; i < 8; ++i) u8(static_cast<std::uint8_t>(value >> (8 * i))); }
void WireWriter::i32(std::int32_t value) { u32(static_cast<std::uint32_t>(value)); }
void WireWriter::f64(double value) { static_assert(sizeof(value) == sizeof(std::uint64_t)); std::uint64_t bits; std::memcpy(&bits, &value, sizeof(bits)); u64(bits); }
void WireWriter::bytes(const void* data, std::size_t size) { if (size) { const auto* p = static_cast<const std::uint8_t*>(data); output_.insert(output_.end(), p, p + size); } }
WireError WireWriter::string(std::string_view value) { if (value.size() > kMaxStringBytes) return WireError::LimitExceeded; u32(static_cast<std::uint32_t>(value.size())); bytes(value.data(), value.size()); return WireError::None; }
WireError WireReader::integer(std::uint64_t& value, std::size_t width) noexcept { if (width > remaining()) return WireError::Truncated; std::uint64_t v = 0; for (std::size_t i = 0; i < width; ++i) v |= std::uint64_t(data_[position_ + i]) << (8 * i); position_ += width; value = v; return WireError::None; }
WireError WireReader::u8(std::uint8_t& value) noexcept { std::uint64_t v; auto e = integer(v, 1); if (e == WireError::None) value = static_cast<std::uint8_t>(v); return e; }
WireError WireReader::u16(std::uint16_t& value) noexcept { std::uint64_t v; auto e = integer(v, 2); if (e == WireError::None) value = static_cast<std::uint16_t>(v); return e; }
WireError WireReader::u32(std::uint32_t& value) noexcept { std::uint64_t v; auto e = integer(v, 4); if (e == WireError::None) value = static_cast<std::uint32_t>(v); return e; }
WireError WireReader::u64(std::uint64_t& value) noexcept { return integer(value, 8); }
WireError WireReader::i32(std::int32_t& value) noexcept { std::uint32_t v; auto e = u32(v); if (e == WireError::None) { static_assert(sizeof(v) == sizeof(value)); std::memcpy(&value, &v, sizeof(value)); } return e; }
WireError WireReader::f64(double& value) noexcept { std::uint64_t v; auto e = u64(v); if (e == WireError::None) std::memcpy(&value, &v, sizeof(value)); return e; }
WireError WireReader::bytes(void* output, std::size_t size) noexcept { if (size > remaining()) return WireError::Truncated; if (size && !output) return WireError::InvalidArgument; if (size) std::memcpy(output, data_ + position_, size); position_ += size; return WireError::None; }
WireError WireReader::string(std::string& value) { auto saved = position_; std::uint32_t size; auto e = u32(size); if (e != WireError::None) return e; if (size > kMaxStringBytes) { position_ = saved; return WireError::LimitExceeded; } if (size > remaining()) { position_ = saved; return WireError::Truncated; } if (size) value.assign(reinterpret_cast<const char*>(data_ + position_), size); else value.clear(); position_ += size; return WireError::None; }
WireError WireReader::checkCount(std::size_t count, std::size_t minElementBytes, std::size_t limit) const noexcept { if (!minElementBytes) return WireError::InvalidArgument; if (count > limit) return WireError::LimitExceeded; return count > remaining() / minElementBytes ? WireError::Truncated : WireError::None; }
}

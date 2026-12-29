#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string_view>
#include <type_traits>

#include <vortex/codec/schema.h>

namespace vortex::codec {

// ==========================================================================
// Zero-copy Reader — interprets wire bytes directly
// ==========================================================================
// Thread-compatible. No allocations, no copies.
//
// Usage:
//   constexpr Schema<3> schema = ...;
//   auto reader = WireReader<decltype(schema)>::from(schema, buffer);
//   int32_t value = reader.field<1>().as_int32();

template <typename SchemaType>
class WireReader {
public:
    struct FieldAccessor {
        const FieldDescriptor* desc;
        std::span<const std::byte> buffer;
        uint32_t offset = 0;

        [[nodiscard]] auto valid() const noexcept -> bool {
            return desc != nullptr && offset < buffer.size();
        }

        [[nodiscard]] auto as_bool() const -> bool;
        [[nodiscard]] auto as_int8() const -> int8_t;
        [[nodiscard]] auto as_int16() const -> int16_t;
        [[nodiscard]] auto as_int32() const -> int32_t;
        [[nodiscard]] auto as_int64() const -> int64_t;
        [[nodiscard]] auto as_uint8() const -> uint8_t;
        [[nodiscard]] auto as_uint16() const -> uint16_t;
        [[nodiscard]] auto as_uint32() const -> uint32_t;
        [[nodiscard]] auto as_uint64() const -> uint64_t;
        [[nodiscard]] auto as_float() const -> float;
        [[nodiscard]] auto as_double() const -> double;
        [[nodiscard]] auto as_string() const -> std::string_view;
        [[nodiscard]] auto as_bytes() const -> std::span<const std::byte>;
        [[nodiscard]] auto as_enum() const -> int32_t;

        [[nodiscard]] auto repeated_count() const -> uint32_t;
        template <typename T>
        [[nodiscard]] auto repeated_at(uint32_t index) const -> T;
    };

    static auto from(SchemaType schema, std::span<const std::byte> buffer) -> WireReader {
        return WireReader(schema, buffer);
    }

    template <uint16_t FieldId>
    [[nodiscard]] auto field() const -> FieldAccessor {
        const auto* desc = schema_.find_field(FieldId);
        return FieldAccessor{desc, buffer_, resolve_offset(desc)};
    }

    [[nodiscard]] auto schema() const noexcept -> const SchemaType& { return schema_; }
    [[nodiscard]] auto buffer() const noexcept -> std::span<const std::byte> { return buffer_; }

private:
    WireReader(SchemaType schema, std::span<const std::byte> buffer)
        : schema_(schema), buffer_(buffer) {}

    [[nodiscard]] auto resolve_offset(const FieldDescriptor* desc) const -> uint32_t;

    SchemaType schema_{};
    std::span<const std::byte> buffer_;
};

// ==========================================================================
// Zero-copy Writer — writes directly to a pre-allocated buffer
// ==========================================================================
template <typename SchemaType>
class WireWriter {
public:
    WireWriter(SchemaType schema, std::span<std::byte> buffer)
        : schema_(schema), buffer_(buffer) {}

    auto set_bool(uint16_t field_id, bool value) -> bool;
    auto set_int8(uint16_t field_id, int8_t value) -> bool;
    auto set_int16(uint16_t field_id, int16_t value) -> bool;
    auto set_int32(uint16_t field_id, int32_t value) -> bool;
    auto set_int64(uint16_t field_id, int64_t value) -> bool;
    auto set_uint8(uint16_t field_id, uint8_t value) -> bool;
    auto set_uint16(uint16_t field_id, uint16_t value) -> bool;
    auto set_uint32(uint16_t field_id, uint32_t value) -> bool;
    auto set_uint64(uint16_t field_id, uint64_t value) -> bool;
    auto set_float(uint16_t field_id, float value) -> bool;
    auto set_double(uint16_t field_id, double value) -> bool;
    auto set_string(uint16_t field_id, std::string_view value) -> bool;
    auto set_bytes(uint16_t field_id, std::span<const std::byte> value) -> bool;
    auto set_enum(uint16_t field_id, int32_t value) -> bool;

    template <typename T>
    auto add_repeated(uint16_t field_id, T value) -> bool;

    [[nodiscard]] auto buffer() const noexcept -> std::span<const std::byte>;
    [[nodiscard]] auto bytes_written() const noexcept -> size_t { return write_pos_; }

private:
    [[nodiscard]] auto resolve_offset(const FieldDescriptor* desc) const -> uint32_t;
    [[nodiscard]] auto write_fixed(uint16_t field_id, const void* src, size_t nbytes) -> bool;

    SchemaType schema_{};
    std::span<std::byte> buffer_;
    size_t write_pos_ = 0;
};

namespace detail {

inline auto is_variable(FieldType type) noexcept -> bool {
    return type == FieldType::kString || type == FieldType::kBytes ||
           type == FieldType::kRepeated;
}

inline auto read_u32(std::span<const std::byte> buffer, uint32_t offset) -> uint32_t {
    uint32_t value = 0;
    if (static_cast<size_t>(offset) + sizeof(value) <= buffer.size()) {
        std::memcpy(&value, buffer.data() + offset, sizeof(value));
    }
    return value;
}

template <typename SchemaType>
auto variable_payload_bytes(const SchemaType& schema,
                            std::span<const std::byte> buffer,
                            const FieldDescriptor& field,
                            uint32_t actual_offset) -> uint32_t {
    (void)schema;
    if (!is_variable(field.type)) return 0;
    if (static_cast<size_t>(actual_offset) + 4 > buffer.size()) return 0;
    auto count_or_len = read_u32(buffer, actual_offset);
    if (field.type == FieldType::kRepeated) {
        // Element size is unknown here; callers that need repeated payload
        // length should use repeated_at. Treat as length-prefixed bytes of
        // `count` units only when used as a skip distance for later fields
        // that were packed after a 4-byte prefix in the schema.
        return 0;
    }
    return count_or_len;
}

template <typename SchemaType>
auto resolve_field_offset(const SchemaType& schema,
                          std::span<const std::byte> buffer,
                          const FieldDescriptor* desc) -> uint32_t {
    if (desc == nullptr) return 0;
    uint32_t extra = 0;
    for (const auto& field : schema.fields) {
        if (field.field_id == desc->field_id) break;
        if (!is_variable(field.type)) continue;
        if (field.offset >= desc->offset) continue;
        auto actual = field.offset + extra;
        extra += variable_payload_bytes(schema, buffer, field, actual);
    }
    return desc->offset + extra;
}

}  // namespace detail

// ==========================================================================
// WireReader implementations
// ==========================================================================

template <typename SchemaType>
auto WireReader<SchemaType>::resolve_offset(const FieldDescriptor* desc) const -> uint32_t {
    return detail::resolve_field_offset(schema_, buffer_, desc);
}

template <typename SchemaType>
auto WireReader<SchemaType>::FieldAccessor::as_bool() const -> bool {
    if (!valid()) return false;
    return buffer[offset] != std::byte{0};
}

template <typename SchemaType>
auto WireReader<SchemaType>::FieldAccessor::as_int8() const -> int8_t {
    if (!valid()) return 0;
    return static_cast<int8_t>(buffer[offset]);
}

#define VORTEX_READ_SCALAR(method, type)                                          \
    template <typename SchemaType>                                                \
    auto WireReader<SchemaType>::FieldAccessor::method() const -> type {          \
        type value{};                                                             \
        if (desc == nullptr) return value;                                        \
        if (static_cast<size_t>(offset) + sizeof(type) > buffer.size()) {         \
            return value;                                                         \
        }                                                                         \
        std::memcpy(&value, buffer.data() + offset, sizeof(type));                \
        return value;                                                             \
    }

VORTEX_READ_SCALAR(as_int16, int16_t)
VORTEX_READ_SCALAR(as_int32, int32_t)
VORTEX_READ_SCALAR(as_int64, int64_t)
VORTEX_READ_SCALAR(as_uint16, uint16_t)
VORTEX_READ_SCALAR(as_uint32, uint32_t)
VORTEX_READ_SCALAR(as_uint64, uint64_t)
VORTEX_READ_SCALAR(as_float, float)
VORTEX_READ_SCALAR(as_double, double)

#undef VORTEX_READ_SCALAR

template <typename SchemaType>
auto WireReader<SchemaType>::FieldAccessor::as_uint8() const -> uint8_t {
    if (!valid()) return 0;
    return static_cast<uint8_t>(buffer[offset]);
}

template <typename SchemaType>
auto WireReader<SchemaType>::FieldAccessor::as_string() const -> std::string_view {
    if (desc == nullptr) return {};
    if (static_cast<size_t>(offset) + sizeof(uint32_t) > buffer.size()) return {};
    auto len = detail::read_u32(buffer, offset);
    auto start = static_cast<size_t>(offset) + sizeof(uint32_t);
    if (start + len > buffer.size()) return {};
    return std::string_view{reinterpret_cast<const char*>(buffer.data() + start), len};
}

template <typename SchemaType>
auto WireReader<SchemaType>::FieldAccessor::as_bytes() const -> std::span<const std::byte> {
    if (desc == nullptr) return {};
    if (static_cast<size_t>(offset) + sizeof(uint32_t) > buffer.size()) return {};
    auto len = detail::read_u32(buffer, offset);
    auto start = static_cast<size_t>(offset) + sizeof(uint32_t);
    if (start + len > buffer.size()) return {};
    return buffer.subspan(start, len);
}

template <typename SchemaType>
auto WireReader<SchemaType>::FieldAccessor::as_enum() const -> int32_t {
    return as_int32();
}

template <typename SchemaType>
auto WireReader<SchemaType>::FieldAccessor::repeated_count() const -> uint32_t {
    if (desc == nullptr) return 0;
    return detail::read_u32(buffer, offset);
}

template <typename SchemaType>
template <typename T>
auto WireReader<SchemaType>::FieldAccessor::repeated_at(uint32_t index) const -> T {
    T value{};
    auto start = static_cast<size_t>(offset) + sizeof(uint32_t) +
                 static_cast<size_t>(index) * sizeof(T);
    if (start + sizeof(T) > buffer.size()) return value;
    std::memcpy(&value, buffer.data() + start, sizeof(T));
    return value;
}

// ==========================================================================
// WireWriter implementations
// ==========================================================================

template <typename SchemaType>
auto WireWriter<SchemaType>::resolve_offset(const FieldDescriptor* desc) const -> uint32_t {
    std::span<const std::byte> view{buffer_.data(), buffer_.size()};
    return detail::resolve_field_offset(schema_, view, desc);
}

template <typename SchemaType>
auto WireWriter<SchemaType>::write_fixed(uint16_t field_id, const void* src, size_t nbytes)
    -> bool {
    auto* desc = schema_.find_field(field_id);
    if (desc == nullptr) return false;
    auto offset = resolve_offset(desc);
    if (static_cast<size_t>(offset) + nbytes > buffer_.size()) return false;
    std::memcpy(buffer_.data() + offset, src, nbytes);
    write_pos_ = std::max(write_pos_, static_cast<size_t>(offset) + nbytes);
    return true;
}

template <typename SchemaType>
auto WireWriter<SchemaType>::set_bool(uint16_t field_id, bool value) -> bool {
    auto byte = value ? std::byte{1} : std::byte{0};
    return write_fixed(field_id, &byte, 1);
}

template <typename SchemaType>
auto WireWriter<SchemaType>::set_int8(uint16_t field_id, int8_t value) -> bool {
    return write_fixed(field_id, &value, sizeof(value));
}

template <typename SchemaType>
auto WireWriter<SchemaType>::set_int16(uint16_t field_id, int16_t value) -> bool {
    return write_fixed(field_id, &value, sizeof(value));
}

template <typename SchemaType>
auto WireWriter<SchemaType>::set_int32(uint16_t field_id, int32_t value) -> bool {
    return write_fixed(field_id, &value, sizeof(value));
}

template <typename SchemaType>
auto WireWriter<SchemaType>::set_int64(uint16_t field_id, int64_t value) -> bool {
    return write_fixed(field_id, &value, sizeof(value));
}

template <typename SchemaType>
auto WireWriter<SchemaType>::set_uint8(uint16_t field_id, uint8_t value) -> bool {
    return write_fixed(field_id, &value, sizeof(value));
}

template <typename SchemaType>
auto WireWriter<SchemaType>::set_uint16(uint16_t field_id, uint16_t value) -> bool {
    return write_fixed(field_id, &value, sizeof(value));
}

template <typename SchemaType>
auto WireWriter<SchemaType>::set_uint32(uint16_t field_id, uint32_t value) -> bool {
    return write_fixed(field_id, &value, sizeof(value));
}

template <typename SchemaType>
auto WireWriter<SchemaType>::set_uint64(uint16_t field_id, uint64_t value) -> bool {
    return write_fixed(field_id, &value, sizeof(value));
}

template <typename SchemaType>
auto WireWriter<SchemaType>::set_float(uint16_t field_id, float value) -> bool {
    return write_fixed(field_id, &value, sizeof(value));
}

template <typename SchemaType>
auto WireWriter<SchemaType>::set_double(uint16_t field_id, double value) -> bool {
    return write_fixed(field_id, &value, sizeof(value));
}

template <typename SchemaType>
auto WireWriter<SchemaType>::set_enum(uint16_t field_id, int32_t value) -> bool {
    return set_int32(field_id, value);
}

template <typename SchemaType>
auto WireWriter<SchemaType>::set_string(uint16_t field_id, std::string_view value) -> bool {
    auto* desc = schema_.find_field(field_id);
    if (desc == nullptr) return false;
    auto offset = resolve_offset(desc);
    auto len = static_cast<uint32_t>(value.size());
    if (static_cast<size_t>(offset) + sizeof(len) + value.size() > buffer_.size()) {
        return false;
    }
    std::memcpy(buffer_.data() + offset, &len, sizeof(len));
    if (!value.empty()) {
        std::memcpy(buffer_.data() + offset + sizeof(len), value.data(), value.size());
    }
    write_pos_ = std::max(write_pos_, static_cast<size_t>(offset) + sizeof(len) + value.size());
    return true;
}

template <typename SchemaType>
auto WireWriter<SchemaType>::set_bytes(uint16_t field_id, std::span<const std::byte> value)
    -> bool {
    auto* desc = schema_.find_field(field_id);
    if (desc == nullptr) return false;
    auto offset = resolve_offset(desc);
    auto len = static_cast<uint32_t>(value.size());
    if (static_cast<size_t>(offset) + sizeof(len) + value.size() > buffer_.size()) {
        return false;
    }
    std::memcpy(buffer_.data() + offset, &len, sizeof(len));
    if (!value.empty()) {
        std::memcpy(buffer_.data() + offset + sizeof(len), value.data(), value.size());
    }
    write_pos_ = std::max(write_pos_, static_cast<size_t>(offset) + sizeof(len) + value.size());
    return true;
}

template <typename SchemaType>
template <typename T>
auto WireWriter<SchemaType>::add_repeated(uint16_t field_id, T value) -> bool {
    auto* desc = schema_.find_field(field_id);
    if (desc == nullptr) return false;
    auto offset = resolve_offset(desc);
    if (static_cast<size_t>(offset) + sizeof(uint32_t) > buffer_.size()) return false;

    uint32_t count = 0;
    std::memcpy(&count, buffer_.data() + offset, sizeof(count));
    auto element_offset = static_cast<size_t>(offset) + sizeof(uint32_t) +
                          static_cast<size_t>(count) * sizeof(T);
    if (element_offset + sizeof(T) > buffer_.size()) return false;
    std::memcpy(buffer_.data() + element_offset, &value, sizeof(T));
    count += 1;
    std::memcpy(buffer_.data() + offset, &count, sizeof(count));
    write_pos_ = std::max(write_pos_, element_offset + sizeof(T));
    return true;
}

template <typename SchemaType>
auto WireWriter<SchemaType>::buffer() const noexcept -> std::span<const std::byte> {
    return buffer_;
}

}  // namespace vortex::codec

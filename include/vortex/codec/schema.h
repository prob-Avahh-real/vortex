#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace vortex::codec {

// ==========================================================================
// Vortex Schema — compile-time and runtime message layout
// ==========================================================================

enum class FieldType : uint8_t {
    kBool = 0,
    kInt8 = 1,
    kInt16 = 2,
    kInt32 = 3,
    kInt64 = 4,
    kUint8 = 5,
    kUint16 = 6,
    kUint32 = 7,
    kUint64 = 8,
    kFloat = 9,
    kDouble = 10,
    kString = 11,
    kBytes = 12,
    kEnum = 13,
    kRepeated = 14,  // Repeated field — stored as count(4) + N × element
};

// Compute the fixed wire size for a primitive type.
constexpr auto field_type_size(FieldType t) -> uint32_t {
    switch (t) {
        case FieldType::kBool:     return 1;
        case FieldType::kInt8:     return 1;
        case FieldType::kInt16:    return 2;
        case FieldType::kInt32:    return 4;
        case FieldType::kInt64:    return 8;
        case FieldType::kUint8:    return 1;
        case FieldType::kUint16:   return 2;
        case FieldType::kUint32:   return 4;
        case FieldType::kUint64:   return 8;
        case FieldType::kFloat:    return 4;
        case FieldType::kDouble:   return 8;
        case FieldType::kString:   return 0;  // Variable-length
        case FieldType::kBytes:    return 0;  // Variable-length
        case FieldType::kEnum:     return 4;  // int32
        case FieldType::kRepeated: return 0;  // Variable-length
    }
    return 0;
}

struct FieldDescriptor {
    const char* name;
    FieldType type;
    uint32_t offset;    // Absolute byte offset from start of the message
    uint32_t size;      // Fixed size in bytes (0 for variable-length)
    uint16_t field_id;  // Proto-compatible field number
};

// Compile-time generated schema for a message type.
template <size_t N>
struct Schema {
    std::array<FieldDescriptor, N> fields;
    size_t total_size;  // Total fixed size of the message

    [[nodiscard]] constexpr auto find_field(uint16_t field_id) const noexcept
        -> const FieldDescriptor* {
        for (const auto& f : fields) {
            if (f.field_id == field_id) return &f;
        }
        return nullptr;
    }

    [[nodiscard]] constexpr auto begin() const noexcept { return fields.begin(); }
    [[nodiscard]] constexpr auto end() const noexcept { return fields.end(); }
};

struct RuntimeSchema {
    const FieldDescriptor* fields;
    size_t field_count;
    size_t total_size;

    [[nodiscard]] auto find_field(uint16_t field_id) const noexcept
        -> const FieldDescriptor* {
        for (size_t i = 0; i < field_count; ++i) {
            if (fields[i].field_id == field_id) return &fields[i];
        }
        return nullptr;
    }
};

}  // namespace vortex::codec

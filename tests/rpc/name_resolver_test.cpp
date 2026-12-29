#include <gtest/gtest.h>
#include <vortex/rpc/name_resolver.h>

#include <cstdint>
#include <vector>

using namespace vortex::rpc;

namespace {

void append_u16(std::vector<uint8_t>& out, uint16_t value) {
    out.push_back(static_cast<uint8_t>((value >> 8) & 0xFF));
    out.push_back(static_cast<uint8_t>(value & 0xFF));
}

void append_name(std::vector<uint8_t>& out, const std::string& name) {
    size_t start = 0;
    while (start < name.size()) {
        auto dot = name.find('.', start);
        if (dot == std::string::npos) dot = name.size();
        auto len = static_cast<uint8_t>(dot - start);
        out.push_back(len);
        out.insert(out.end(), name.begin() + static_cast<std::ptrdiff_t>(start),
                   name.begin() + static_cast<std::ptrdiff_t>(dot));
        start = dot + 1;
    }
    out.push_back(0);
}

auto make_srv_response() -> std::vector<uint8_t> {
    std::vector<uint8_t> msg;
    // Header: QR=1, QDCOUNT=1, ANCOUNT=2
    msg.insert(msg.end(), {0x12, 0x34, 0x81, 0x80, 0x00, 0x01, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00});
    append_name(msg, "_rpc._tcp.example.com");
    append_u16(msg, 33);  // SRV
    append_u16(msg, 1);   // IN

    auto add_answer = [&](uint16_t priority, uint16_t weight, uint16_t port, const std::string& target) {
        append_name(msg, "_rpc._tcp.example.com");
        append_u16(msg, 33);
        append_u16(msg, 1);
        msg.insert(msg.end(), {0x00, 0x00, 0x00, 0x3C});  // TTL
        auto rdlength_pos = msg.size();
        append_u16(msg, 0);
        auto rdata_start = msg.size();
        append_u16(msg, priority);
        append_u16(msg, weight);
        append_u16(msg, port);
        append_name(msg, target);
        auto rdlength = static_cast<uint16_t>(msg.size() - rdata_start);
        msg[rdlength_pos] = static_cast<uint8_t>((rdlength >> 8) & 0xFF);
        msg[rdlength_pos + 1] = static_cast<uint8_t>(rdlength & 0xFF);
    };

    add_answer(10, 5, 8080, "b.example.com");
    add_answer(5, 1, 9090, "a.example.com");
    return msg;
}

}  // namespace

TEST(NameResolver, DnsSrvQueryName) {
    DnsSrvBackend backend("example.com", "tcp");
    EXPECT_EQ(backend.query_name(), "_example.com._tcp");

    DnsSrvBackend full("_rpc._tcp.example.com");
    EXPECT_EQ(full.query_name(), "_rpc._tcp.example.com");
}

TEST(NameResolver, DnsSrvParsesAndOrdersRecords) {
    auto endpoints = DnsSrvBackend::parse_srv_response(make_srv_response());
    ASSERT_EQ(endpoints.size(), 2u);
    EXPECT_EQ(endpoints[0].address, "a.example.com:9090");
    EXPECT_EQ(endpoints[1].address, "b.example.com:8080");
    EXPECT_DOUBLE_EQ(endpoints[1].weight, 5.0);
}

TEST(NameResolver, InMemoryRegistryUpdates) {
    auto registry = std::make_shared<InMemoryRegistry>();
    registry->upsert({"10.0.0.1:8080", 1.0, "n1"});
    registry->upsert({"10.0.0.2:8080", 2.0, "n2"});

    InMemoryRegistryBackend backend(registry);
    auto first = backend.resolve();
    ASSERT_EQ(first.size(), 2u);

    registry->remove("n1");
    auto second = backend.resolve();
    ASSERT_EQ(second.size(), 1u);
    EXPECT_EQ(second[0].id, "n2");
}

TEST(NameResolver, RefreshPicksUpRegistryChanges) {
    auto registry = std::make_shared<InMemoryRegistry>();
    registry->upsert({"10.0.0.1:8080", 1.0, "n1"});

    NameResolver::Config cfg;
    cfg.enable_background_refresh = false;
    NameResolver resolver(cfg);
    resolver.set_backend(std::make_unique<InMemoryRegistryBackend>(registry));

    auto first = resolver.resolve();
    ASSERT_EQ(first.size(), 1u);

    registry->upsert({"10.0.0.2:8080", 1.0, "n2"});
    resolver.refresh();
    auto second = resolver.resolve();
    EXPECT_EQ(second.size(), 2u);
}

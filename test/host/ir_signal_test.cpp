#include <doctest/doctest.h>

#include "redbridge/ir_signal.hpp"

using namespace rb;

TEST_CASE("NEC encodes leader, 32 LSB-first bits per byte, and a stop mark")
{
    const Timings t = nec::encode(0x807F02FD);
    REQUIRE(t.size() == nec::kFrameLength);
    CHECK(t[0] == nec::kLeaderMarkUs);
    CHECK(t[1] == nec::kLeaderSpaceUs);
    // First byte 0x80 is sent LSB first: seven zeros, then a one.
    for (int bit = 0; bit < 7; ++bit) {
        CHECK(t[3 + 2 * bit] == nec::kZeroSpaceUs);
    }
    CHECK(t[3 + 2 * 7] == nec::kOneSpaceUs);
    CHECK(t.back() == nec::kBitMarkUs);
}

TEST_CASE("NEC round-trips through encode and decode")
{
    for (const std::uint32_t code : {0x00FF00FFU, 0x807F02FDU, 0x20DF10EFU, 0xFFFFFFFFU, 0x00000000U}) {
        CAPTURE(code);
        CHECK(nec::decode(nec::encode(code)) == code);
    }
}

TEST_CASE("NEC decode tolerates real receiver distortion")
{
    // TSOP-style receivers stretch marks and shorten spaces by ~100-150 µs.
    Timings t = nec::encode(0x20DF10EF);
    for (std::size_t i = 0; i < t.size(); ++i) {
        t[i] = static_cast<std::uint16_t>(i % 2 == 0 ? t[i] + 140 : t[i] - 140);
    }
    CHECK(nec::decode(t) == 0x20DF10EFU);

    SUBCASE("with a trailing idle space")
    {
        t.push_back(30000);
        CHECK(nec::decode(t) == 0x20DF10EFU);
    }
}

TEST_CASE("NEC decode rejects other shapes")
{
    CHECK_FALSE(nec::decode(Timings{9000, 4500, 560}).has_value());

    SUBCASE("wrong leader")
    {
        Timings t = nec::encode(0x12345678);
        t[0] = 3400;
        t[1] = 1700;
        CHECK_FALSE(nec::decode(t).has_value());
    }
    SUBCASE("longer frame with an NEC-like leader stays raw")
    {
        Timings t = nec::encode(0x12345678);
        t.insert(t.end() - 1, {562, 562, 562, 1687});
        CHECK_FALSE(nec::decode(t).has_value());
    }
}

TEST_CASE("NEC repeat frame is recognised")
{
    CHECK(nec::isRepeat(Timings{9000, 2250, 562}));
    CHECK_FALSE(nec::isRepeat(nec::encode(0x807F02FD)));
}

TEST_CASE("classify keeps unknown protocols raw and decodes NEC")
{
    const IrSignal nec = classify(nec::encode(0x807F02FD));
    CHECK(nec.protocol == IrProtocol::Nec);
    CHECK(nec.code == 0x807F02FDU);
    CHECK(nec.timings() == nec::encode(0x807F02FD));

    const Timings raw{3400, 1700, 430, 1290, 430, 430, 430};
    const IrSignal r = classify(raw);
    CHECK(r.protocol == IrProtocol::Raw);
    CHECK(r.timings() == raw);
}

TEST_CASE("equivalent compares frames within tolerance")
{
    const Timings a{3400, 1700, 430, 1290, 430};
    CHECK(equivalent(a, Timings{3500, 1650, 520, 1250, 400}));
    CHECK_FALSE(equivalent(a, Timings{3400, 1700, 430, 430, 430}));
    CHECK_FALSE(equivalent(a, Timings{3400, 1700, 430}));
    CHECK_FALSE(equivalent(Timings{}, Timings{}));
}

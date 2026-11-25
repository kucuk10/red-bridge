#include <doctest/doctest.h>

#include "fixtures.hpp"
#include "redbridge/json.hpp"

using namespace rb;

TEST_CASE("device round-trips through JSON text")
{
    for (Device d : {test::menuFan(), test::steppedAc(true)}) {
        d.state.on = true;
        d.state.mode = ActionId::ModeCool;
        d.state.levels[ActionId::Speed] = 50;
        CAPTURE(d.name);
        const std::string text = json::print(*json::toJson(d));
        const auto parsed = json::parse(text);
        REQUIRE(parsed.has_value());
        const auto back = json::deviceFromJson(**parsed);
        REQUIRE_MESSAGE(back.has_value(), (back ? "" : back.error().message));
        CHECK(*back == d);
    }
}

TEST_CASE("NEC codes are stored as hex strings")
{
    const auto node = json::toJson(IrSignal::nec(0x807F02FD));
    const std::string text = json::print(*node);
    CHECK(text.find("\"0x807F02FD\"") != std::string::npos);
    CHECK(text.find("timings") == std::string::npos);
}

TEST_CASE("malformed input is reported, not crashed on")
{
    const auto check = [](std::string_view text, std::string_view expect) {
        CAPTURE(text);
        const auto root = json::parse(text);
        REQUIRE(root.has_value());
        const auto d = json::deviceFromJson(**root);
        REQUIRE_FALSE(d.has_value());
        CHECK(d.error().message.find(expect) != std::string::npos);
    };
    check(R"({"name":"x","type":"fan"})", "id");
    check(R"({"id":"a","name":"x","type":"toaster"})", "toaster");
    check(R"({"id":"a","name":"x","type":"fan","frameRepeat":1.5})", "frameRepeat");
    check(R"({"id":"a","name":"x","type":"fan","commands":[{"id":"c","name":"P","signal":{"protocol":"nec","code":"zz"}}]})",
          "hex");
    check(R"({"id":"a","name":"x","type":"fan","actions":{"powerOn":{"steps":[{"command":"nope"}]}}})", "nope");
    check(R"({"id":"a","name":"x","type":"fan","actions":{"warp":{"steps":[]}}})", "warp");
    check(R"({"id":"a","name":"x","type":"fan","commands":[{"id":"c","name":"P","signal":{"protocol":"raw","timings":[70000]}}]})",
          "range");

    CHECK_FALSE(json::parse("{not json").has_value());
}

TEST_CASE("actionsFromJson leaves the device untouched on error")
{
    Device d = test::menuFan();
    const Device before = d;
    const auto root = json::parse(R"({"powerOn":{"steps":[]},"speed":{"mode":"sideways"}})");
    REQUIRE(root.has_value());
    CHECK_FALSE(json::actionsFromJson(**root, d).has_value());
    CHECK(d == before);
}

TEST_CASE("null unbinds an action")
{
    Device d = test::menuFan();
    const auto root = json::parse(R"({"powerOn":{"steps":[{"command":"power"}]},"swingOn":null})");
    REQUIRE(root.has_value());
    REQUIRE(json::actionsFromJson(**root, d).has_value());
    CHECK(d.triggers.size() == 1);
    CHECK(d.levels.empty());
    CHECK(d.triggers.at(ActionId::PowerOn).steps.at(0).repeat == 1);
}

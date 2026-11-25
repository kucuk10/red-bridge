#include <doctest/doctest.h>

#include <set>

#include "fixtures.hpp"
#include "redbridge/accessory.hpp"
#include "redbridge/device.hpp"

using namespace rb;

TEST_CASE("every action key round-trips")
{
    for (const auto type : {AccessoryType::Fan, AccessoryType::AirConditioner, AccessoryType::Television,
                            AccessoryType::Light, AccessoryType::Switch, AccessoryType::WindowCovering}) {
        CHECK(accessoryTypeFromKey(toKey(type)) == type);
        for (const ActionSpec& spec : actionsFor(type)) {
            CHECK(actionFromKey(spec.key) == spec.id);
            CHECK(findAction(type, spec.id) != nullptr);
        }
    }
    CHECK_FALSE(actionFromKey("nope").has_value());
    CHECK(findAction(AccessoryType::Switch, ActionId::Speed) == nullptr);
}

TEST_CASE("fixtures are valid")
{
    CHECK(validate(test::menuFan()).has_value());
    CHECK(validate(test::steppedAc(true)).has_value());
}

TEST_CASE("validate rejects broken references and ranges")
{
    Device d = test::menuFan();

    SUBCASE("unknown command in a step")
    {
        d.triggers[ActionId::PowerOn].steps[0].command = "missing";
        const auto r = validate(d);
        REQUIRE_FALSE(r.has_value());
        CHECK(r.error().message.find("missing") != std::string::npos);
    }
    SUBCASE("action from another type")
    {
        d.triggers[ActionId::ModeCool] = Sequence{{{"power", 1, 0}}};
        CHECK_FALSE(validate(d).has_value());
    }
    SUBCASE("zero repeat")
    {
        d.triggers[ActionId::PowerOn].steps[0].repeat = 0;
        CHECK_FALSE(validate(d).has_value());
    }
    SUBCASE("levels out of order")
    {
        std::swap(d.levels[ActionId::Speed].levels[0], d.levels[ActionId::Speed].levels[1]);
        CHECK_FALSE(validate(d).has_value());
    }
    SUBCASE("duplicate command id")
    {
        d.commands.push_back(d.commands.front());
        CHECK_FALSE(validate(d).has_value());
    }
    SUBCASE("frame repeat out of range")
    {
        d.frameRepeat = 0;
        CHECK_FALSE(validate(d).has_value());
    }
}

TEST_CASE("actionsUsing and boundActionCount")
{
    const Device d = test::menuFan();
    const auto uses = d.actionsUsing("power");
    CHECK(uses.size() == 2);
    CHECK(d.actionsUsing("ok").size() == 1); // Rotation speed
    CHECK(d.actionsUsing("nothing").empty());
    CHECK(d.boundActionCount() == actionsFor(AccessoryType::Fan).size());

    Device bare = d;
    bare.triggers.erase(ActionId::SwingOff);
    CHECK(bare.boundActionCount() == d.boundActionCount() - 1);
}

TEST_CASE("generateId is 8 URL-safe characters")
{
    std::uint32_t state = 12345;
    const RandomSource rng = [&] { return state = state * 1664525U + 1013904223U; };
    std::set<std::string> seen;
    for (int i = 0; i < 1000; ++i) {
        const std::string id = generateId(rng);
        CHECK(id.size() == 8);
        CHECK(id.find_first_not_of("abcdefghijkmnpqrstuvwxyz23456789") == std::string::npos);
        seen.insert(id);
    }
    CHECK(seen.size() == 1000);
}

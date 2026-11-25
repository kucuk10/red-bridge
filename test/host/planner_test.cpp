#include <doctest/doctest.h>

#include <algorithm>

#include "fixtures.hpp"
#include "redbridge/planner.hpp"

using namespace rb;

namespace {

std::vector<std::string> names(const Plan& p)
{
    std::vector<std::string> out;
    for (const Press& press : p.presses) {
        out.push_back(press.commandName);
    }
    return out;
}

std::size_t count(const Plan& p, std::string_view name)
{
    return static_cast<std::size_t>(std::ranges::count(p.presses, name, &Press::commandName));
}

} // namespace

TEST_CASE("toggle power is only sent when the assumed state differs")
{
    Device d = test::menuFan();
    d.state.on = false;

    const auto on = plan(d, SetPower{true});
    REQUIRE(on.has_value());
    CHECK(names(*on) == std::vector<std::string>{"Power"});
    CHECK(on->next.on);
    CHECK_FALSE(on->skipped);

    d.state = on->next;
    const auto again = plan(d, SetPower{true});
    REQUIRE(again.has_value());
    CHECK(again->presses.empty());
    CHECK(again->skipped);

    SUBCASE("unless skipping is turned off")
    {
        d.skipMatchingState = false;
        const auto forced = plan(d, SetPower{true});
        REQUIRE(forced.has_value());
        CHECK(forced->presses.size() == 1);
    }
}

TEST_CASE("per-level binding snaps to the nearest level and sends its sequence")
{
    Device d = test::menuFan();

    const auto p = plan(d, SetLevel{ActionId::Speed, 70});
    REQUIRE(p.has_value());
    CHECK(p->appliedLevel == 75);
    CHECK(p->next.levels.at(ActionId::Speed) == 75);
    // Menu, Down×2, OK, Speed-×4, Speed+×2, OK
    CHECK(p->presses.size() == 1 + 2 + 1 + 4 + 2 + 1);
    CHECK(p->presses.front().commandName == "Menu");
    CHECK(p->presses.front().waitMs == 500);
    CHECK(count(*p, "Speed +") == 2);
    CHECK(p->presses.back().commandName == "OK");
    CHECK(p->durationMs(110) == 11 * 110 + 500 + 2 * 250 + 400 + 4 * 200 + 2 * 200);

    SUBCASE("ties round up")
    {
        const auto tie = plan(d, SetLevel{ActionId::Speed, 38}); // between 25 and 50, nearer 50
        REQUIRE(tie.has_value());
        CHECK(tie->appliedLevel == 50);
        const auto exact = plan(d, SetLevel{ActionId::Speed, 37});
        CHECK(exact->appliedLevel == 25);
    }
    SUBCASE("same level is skipped")
    {
        d.state.levels[ActionId::Speed] = 75;
        const auto same = plan(d, SetLevel{ActionId::Speed, 80});
        REQUIRE(same.has_value());
        CHECK(same->skipped);
        CHECK(same->presses.empty());
    }
}

TEST_CASE("stepped binding moves by the difference from the assumed level")
{
    Device d = test::steppedAc(false);
    d.state.levels[ActionId::TargetTemperature] = 22;

    const auto up = plan(d, SetLevel{ActionId::TargetTemperature, 25});
    REQUIRE(up.has_value());
    CHECK(names(*up) == std::vector<std::string>(3, "Temp +"));
    CHECK(up->presses.front().waitMs == 300);

    const auto down = plan(d, SetLevel{ActionId::TargetTemperature, 18});
    REQUIRE(down.has_value());
    CHECK(names(*down) == std::vector<std::string>(4, "Temp -"));

    SUBCASE("unknown starting level falls back to a reset")
    {
        d.state.levels.clear();
        const auto p = plan(d, SetLevel{ActionId::TargetTemperature, 18});
        REQUIRE(p.has_value());
        CHECK(count(*p, "Temp -") == 14);
        CHECK(count(*p, "Temp +") == 2);
    }
}

TEST_CASE("stepped binding with resetFirst always starts from the lowest level")
{
    Device d = test::steppedAc(true);
    d.state.levels[ActionId::TargetTemperature] = 22;
    const auto p = plan(d, SetLevel{ActionId::TargetTemperature, 23});
    REQUIRE(p.has_value());
    CHECK(count(*p, "Temp -") == 14);
    CHECK(count(*p, "Temp +") == 7);
    // All downs come before any up.
    const auto firstUp = std::ranges::find(p->presses, std::string("Temp +"), &Press::commandName);
    CHECK(std::all_of(firstUp, p->presses.end(), [](const Press& x) { return x.commandName == "Temp +"; }));
}

TEST_CASE("exclusive triggers track mode and skip repeats")
{
    Device d = test::steppedAc(true);
    d.triggers[ActionId::ModeCool] = Sequence{{{"power", 1, 0}}};

    const auto cool = plan(d, Trigger{ActionId::ModeCool});
    REQUIRE(cool.has_value());
    CHECK(cool->next.mode == ActionId::ModeCool);
    CHECK(cool->presses.size() == 1);

    d.state = cool->next;
    CHECK(plan(d, Trigger{ActionId::ModeCool})->skipped);

    // Unbound action: success, nothing sent, state still tracked.
    const auto heat = plan(d, Trigger{ActionId::ModeHeat});
    REQUIRE(heat.has_value());
    CHECK(heat->presses.empty());
    CHECK(heat->next.mode == ActionId::ModeHeat);
}

TEST_CASE("window covering open/close maps to power")
{
    Device d;
    d.id = "blinds01";
    d.name = "Blinds";
    d.type = AccessoryType::WindowCovering;
    d.commands = {test::necCommand("up", "Up", 1), test::necCommand("dn", "Down", 2)};
    d.triggers[ActionId::Open] = Sequence{{{"up", 1, 0}}};
    d.triggers[ActionId::Close] = Sequence{{{"dn", 1, 0}}};

    const auto open = plan(d, SetPower{true});
    REQUIRE(open.has_value());
    CHECK(names(*open) == std::vector<std::string>{"Up"});
    CHECK(open->next.open);
}

TEST_CASE("requests for actions the type does not have are rejected")
{
    const Device d = test::menuFan();
    CHECK_FALSE(plan(d, Trigger{ActionId::ModeCool}).has_value());
    CHECK_FALSE(plan(d, SetLevel{ActionId::Brightness, 50}).has_value());
    CHECK_FALSE(plan(d, Trigger{ActionId::Speed}).has_value());
}

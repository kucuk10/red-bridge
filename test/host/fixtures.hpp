#pragma once

#include "redbridge/device.hpp"

namespace rb::test {

inline IrCommand necCommand(std::string id, std::string name, std::uint32_t code)
{
    return IrCommand{.id = std::move(id), .name = std::move(name), .signal = IrSignal::nec(code)};
}

/// A fan whose speed is set through a menu, like the one in the UI mockup.
inline Device menuFan()
{
    Device d;
    d.id = "fan00001";
    d.name = "Living Room Fan";
    d.room = "Living Room";
    d.type = AccessoryType::Fan;
    d.commands = {
        necCommand("power", "Power", 0x807F02FD), necCommand("spup", "Speed +", 0x807F12ED),
        necCommand("spdn", "Speed -", 0x807F32CD), necCommand("swing", "Swing", 0x807F0AF5),
        necCommand("menu", "Menu", 0x807F22DD),    necCommand("down", "Down", 0x807F58A7),
        necCommand("ok", "OK", 0x807FA857),
    };
    d.triggers[ActionId::PowerOn] = Sequence{{{"power", 1, 0}}};
    d.triggers[ActionId::PowerOff] = Sequence{{{"power", 1, 0}}};
    d.triggers[ActionId::SwingOn] = Sequence{{{"swing", 1, 0}}};
    d.triggers[ActionId::SwingOff] = Sequence{{{"swing", 1, 0}}};

    LevelBinding speed;
    speed.mode = LevelBinding::Mode::PerLevel;
    for (int n = 1; n <= 4; ++n) {
        Sequence s{{{"menu", 1, 500}, {"down", 2, 250}, {"ok", 1, 400}, {"spdn", 4, 200}}};
        if (n > 1) {
            s.steps.push_back({"spup", static_cast<std::uint8_t>(n - 1), 200});
        }
        s.steps.push_back({"ok", 1, 0});
        speed.levels.push_back(Level{.value = n * 25, .sequence = s});
    }
    d.levels[ActionId::Speed] = speed;
    return d;
}

/// An AC with Temp +/- buttons, set up for stepped levels 16-30 °C.
inline Device steppedAc(bool resetFirst)
{
    Device d;
    d.id = "ac000001";
    d.name = "Bedroom AC";
    d.type = AccessoryType::AirConditioner;
    d.commands = {
        IrCommand{.id = "power", .name = "Power", .signal = IrSignal::fromRaw({3400, 1700, 430, 1290, 430})},
        necCommand("tup", "Temp +", 0x10EF20DF),
        necCommand("tdn", "Temp -", 0x10EFA05F),
    };
    LevelBinding temp;
    temp.mode = LevelBinding::Mode::Stepped;
    for (int v = 16; v <= 30; ++v) {
        temp.levels.push_back(Level{.value = v});
    }
    temp.up = "tup";
    temp.down = "tdn";
    temp.stepWaitMs = 300;
    temp.resetFirst = resetFirst;
    d.levels[ActionId::TargetTemperature] = temp;
    return d;
}

} // namespace rb::test

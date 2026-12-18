#include "ps2wii/button_probe.hpp"
#include "ps2wii/controls.hpp"
#include <cassert>

int main() {
    using namespace ps2wii::input;
    // Same two synthetic pulses and boot key as the host packing test.
    std::uint8_t data[] = {'P','2','B','1',2, 0,0,1,2,3,13, 0,0,1,6,1,0, 'T'};
    ps2wii::ButtonProbe probe;
    assert(!probe.buttons(258));
    assert(probe.decode(data, sizeof data, "T"));
    assert(!probe.buttons(257) && probe.buttons(258) == DpadDown);
    assert(probe.buttons(260) == DpadDown && !probe.buttons(261));
    assert(probe.buttons(262) == Cross && !probe.buttons(263));
    Controls controls;
    controls.bindings[0] = 1;
    ControllerState state;
    state.buttons = probe.buttons(262);
    assert(!map_primary(controls, state, true, {}).buttons);
    state.connected = true;
    assert(map_primary(controls, state, true, {}).buttons == Circle);
    assert(!probe.decode(data, sizeof data, "X") && !probe.buttons(262));
    for (unsigned n = 0; n < sizeof data; ++n) assert(!probe.decode(data, n, "T"));
    data[14] = 5; // no released VBlank between pulses
    assert(!probe.decode(data, sizeof data, "T"));
    data[14] = 6;
    data[16] = 16;
    assert(!probe.decode(data, sizeof data, "T"));
    data[16] = 0;
    data[15] = 61;
    assert(!probe.decode(data, sizeof data, "T"));
}

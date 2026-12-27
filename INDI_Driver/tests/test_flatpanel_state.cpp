// Unit tests for FlatPanelState. No INDI or Bluetooth dependencies.
#include "flatpanel_state.h"

#include <cstdio>
#include <cstdlib>

namespace
{

int failures = 0;

#define CHECK(expr)                                                                      \
    do                                                                                   \
    {                                                                                    \
        if (!(expr))                                                                     \
        {                                                                                \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr);         \
            ++failures;                                                                  \
        }                                                                                \
    } while (0)

void testInitialState()
{
    FlatPanelState state;
    CHECK(!state.lightOn());
    CHECK(state.brightness() == 512);
    CHECK(state.lastNonZero() == 512);
    CHECK(state.onTarget() == 512);
    CHECK(!state.onRestoresLast());
    CHECK(state.reconnectTarget() == 0);
}

void testInitializeClampsSavedValue()
{
    FlatPanelState state(0);
    CHECK(state.lastNonZero() == 1);
    CHECK(state.brightness() == 1);
    CHECK(!state.lightOn());

    state.initialize(4000);
    CHECK(state.lastNonZero() == FlatPanelState::MAX_BRIGHTNESS);
    CHECK(state.brightness() == FlatPanelState::MAX_BRIGHTNESS);

    state.initialize(333);
    CHECK(state.lastNonZero() == 333);
    CHECK(state.brightness() == 333);
    CHECK(!state.lightOn());
}

void testBrightnessWhileOffDoesNotLight()
{
    FlatPanelState state(512);
    state.setBrightnessWhileOff(256);
    CHECK(!state.lightOn());
    CHECK(state.brightness() == 256);
    CHECK(state.lastNonZero() == 256);
    CHECK(state.onTarget() == 256);
    CHECK(state.reconnectTarget() == 0);
}

void testZeroWhileOffKeepsLastNonZero()
{
    FlatPanelState state(333);
    state.setBrightnessWhileOff(0);
    CHECK(!state.lightOn());
    CHECK(state.brightness() == 0);
    CHECK(state.lastNonZero() == 333);
    CHECK(state.onTarget() == 333);
    CHECK(state.onRestoresLast());

    state.commitOn(state.onTarget());
    CHECK(state.lightOn());
    CHECK(state.brightness() == 333);
    CHECK(!state.onRestoresLast());
}

void testOnThenBrightnessChanges()
{
    FlatPanelState state(512);
    state.commitOn(state.onTarget());
    CHECK(state.lightOn());
    CHECK(state.brightness() == 512);

    state.commitBrightnessWhileOn(1000);
    CHECK(state.lightOn());
    CHECK(state.brightness() == 1000);
    CHECK(state.lastNonZero() == 1000);

    state.commitBrightnessWhileOn(2000); // clamped
    CHECK(state.brightness() == FlatPanelState::MAX_BRIGHTNESS);
    CHECK(state.lastNonZero() == FlatPanelState::MAX_BRIGHTNESS);
}

void testZeroWhileOnTurnsOffAndPreservesLast()
{
    FlatPanelState state(512);
    state.commitOn(512);
    state.commitBrightnessWhileOn(512);

    state.commitBrightnessWhileOn(0);
    CHECK(!state.lightOn());
    CHECK(state.brightness() == 0);
    CHECK(state.lastNonZero() == 512);
    CHECK(state.onRestoresLast());
    CHECK(state.reconnectTarget() == 0);

    state.commitOn(state.onTarget());
    CHECK(state.lightOn());
    CHECK(state.brightness() == 512);
    CHECK(state.lastNonZero() == 512);
}

void testOffKeepsDesiredBrightnessForNextOn()
{
    FlatPanelState state(512);
    state.commitOn(777);
    state.commitOff();
    CHECK(!state.lightOn());
    CHECK(state.brightness() == 777);
    CHECK(state.lastNonZero() == 777);
    CHECK(state.onTarget() == 777);
    CHECK(state.reconnectTarget() == 0);

    state.commitOn(state.onTarget());
    CHECK(state.lightOn());
    CHECK(state.brightness() == 777);
}

void testReconnectTargetAndRestore()
{
    FlatPanelState state(333);
    state.setBrightnessWhileOff(256);
    CHECK(state.reconnectTarget() == 0); // OFF stays off

    state.commitOn(256);
    CHECK(state.reconnectTarget() == 256); // ON restores cached brightness

    state.commitBrightnessWhileOn(0);
    CHECK(!state.lightOn());
    CHECK(state.reconnectTarget() == 0);

    // ON at intensity 0 (last non-zero 256): reconnect must restore 256.
    CHECK(state.onRestoresLast());
    state.commitOn(state.onTarget());
    CHECK(!state.onRestoresLast());
    CHECK(state.lightOn());
    CHECK(state.reconnectTarget() == 256);

    state.commitReconnectRestore(200);
    CHECK(state.lightOn());
    CHECK(state.brightness() == 200);
    CHECK(state.lastNonZero() == 200);

    // Restore while OFF is a no-op.
    state.commitOff();
    state.commitReconnectRestore(999);
    CHECK(!state.lightOn());
    CHECK(state.brightness() == 200);
    CHECK(state.lastNonZero() == 200);
}

void testOnAtZeroRestoresLast()
{
    FlatPanelState state(640);
    state.setBrightnessWhileOff(0);
    CHECK(state.onRestoresLast());
    CHECK(state.onTarget() == 640);

    state.commitOn(state.onTarget());
    CHECK(state.lightOn());
    CHECK(state.brightness() == 640);
    CHECK(!state.onRestoresLast());
    CHECK(state.onTarget() == 640);
}

} // namespace

int main()
{
    testInitialState();
    testInitializeClampsSavedValue();
    testBrightnessWhileOffDoesNotLight();
    testZeroWhileOffKeepsLastNonZero();
    testOnThenBrightnessChanges();
    testZeroWhileOnTurnsOffAndPreservesLast();
    testOffKeepsDesiredBrightnessForNextOn();
    testReconnectTargetAndRestore();
    testOnAtZeroRestoresLast();

    if (failures != 0)
    {
        std::fprintf(stderr, "%d check(s) failed.\n", failures);
        return EXIT_FAILURE;
    }
    std::printf("FlatPanelState: all checks passed.\n");
    return EXIT_SUCCESS;
}

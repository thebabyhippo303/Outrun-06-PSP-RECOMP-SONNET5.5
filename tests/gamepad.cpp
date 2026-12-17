// Exercise the live controller adapter against SDL3's virtual gamepad.
#include <SDL3/SDL.h>
#include "gamepad.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>

#define CHECK(test) do { if (!(test)) { \
  std::fprintf(stderr, "line %d: %s failed (%s)\n", __LINE__, #test, SDL_GetError()); \
  return EXIT_FAILURE; } } while (0)

int main() {
  CHECK(SDL_InitSubSystem(SDL_INIT_GAMEPAD));
  int count = 0;
  auto* present = SDL_GetGamepads(&count);
  SDL_free(present);
  if (count != 0) {
    std::puts("Skipping virtual-pad check with a real controller attached.");
    return 77;
  }
  auto* pad = or_pad_open();
  CHECK(pad);
  SDL_VirtualJoystickDesc spec;
  SDL_INIT_INTERFACE(&spec);
  spec.name = "OutRun virtual pad";
  spec.type = SDL_JOYSTICK_TYPE_GAMEPAD;
  spec.naxes = SDL_GAMEPAD_AXIS_COUNT;
  spec.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
  for (int pass = 0; pass < 2; ++pass) {
    const auto id = SDL_AttachVirtualJoystick(&spec);
    CHECK(id != 0 && SDL_IsGamepad(id));
    auto* joystick = SDL_OpenJoystick(id);
    CHECK(joystick);
    for (int i=0; i<32; ++i) or_pad_poll(pad, 1);
    CHECK(or_pad_name(pad) && !std::strcmp(or_pad_name(pad), spec.name));
    const uint32_t expected[] = {
      0x4000, 0x2000, 0x8000, 0x1000, 0x1, 0, 0x8, 0, 0,
      0x100, 0x200, 0x10, 0x40, 0x80, 0x20
    };
    for (int i = 0; i < 15; ++i) {
      CHECK(SDL_SetJoystickVirtualButton(joystick, i, true));
      CHECK(or_pad_poll(pad, 1).buttons == expected[i]);
      CHECK(SDL_SetJoystickVirtualButton(joystick, i, false));
      CHECK(!or_pad_poll(pad, 1).buttons);
    }
    CHECK(SDL_SetJoystickVirtualAxis(joystick, SDL_GAMEPAD_AXIS_LEFTX, 2000));
    CHECK(or_pad_poll(pad, 1).lx == 128);
    CHECK(SDL_SetJoystickVirtualAxis(joystick, SDL_GAMEPAD_AXIS_LEFTY, -32768));
    CHECK(SDL_SetJoystickVirtualAxis(joystick, SDL_GAMEPAD_AXIS_LEFTX, 32767));
    CHECK(SDL_SetJoystickVirtualButton(joystick, SDL_GAMEPAD_BUTTON_EAST, true));
    OrButtons b = or_pad_poll(pad, 1);
    CHECK(b.lx == 255 && b.ly == 1 && b.buttons == 0x2000);
    b = or_pad_poll(pad, 0);
    CHECK(b.lx == 128 && b.ly == 128 && !b.buttons);
    CHECK(SDL_SetJoystickVirtualAxis(joystick, SDL_GAMEPAD_AXIS_LEFTX, 16384));
    CHECK(or_pad_poll(pad, 1).lx == 191);
    SDL_CloseJoystick(joystick);
    CHECK(SDL_DetachVirtualJoystick(id));
    b = or_pad_poll(pad, 1);
    CHECK(!or_pad_name(pad) && !b.buttons && b.lx == 128 && b.ly == 128);
  }
  or_pad_close(pad);
  SDL_Quit();
  std::puts("PASS: buttons, stick, focus, disconnect and reconnect");
  return 0;
}

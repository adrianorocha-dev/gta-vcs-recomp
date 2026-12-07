// Modern gamepad controls (docs/CONTROLS.md "Modern controls"; Gamepad > Control scheme): the layout of the newer GTAs
// (V, VI, the Trilogy's Definitive Edition) on the game's DualShock 2, by what the player is doing.
//
// - On foot: LT aims (R1), RT fires (Circle), the D-pad's left / right change weapon (L2 / R2: the target, locked on),
//   X while aiming reloads. Aim mode Hybrid: LT locks on as the game does; pushing the right stick, or no one to lock on
//   to, turns it into free aim (game/vcs_aim.h), as in GTA San Andreas.
// - Driving a car, bike or boat: RT accelerates (Cross), LT brakes / reverses (Square) - analog, by how far the trigger is
//   pulled (the game's pressure-sensitive buttons, game-internals.md 12a) -, A is the handbrake (R1), RB shoots (Circle),
//   X / B look left / right (L2 / R2; both: behind). Aircraft: RT / LT up / down, LB / RB turn (L2 / R2).
// - A scope (snipers, rocket launcher, camera, binoculars) turns with the right stick - the game's own scopes take the
//   left -, and the left stick up / down zooms in / out.
// - The pause menu: B goes back (the PS2's Triangle; Y is its Circle); its map zooms with LT / RT (L1 / R1). Elsewhere
//   (the game holding the controls, a passenger seat) the gamepad is the PS2's: A Cross, B Circle, X Square, Y
//   Triangle, LB / RB L1 / R1, LT / RT L2 / R2.
// - Getting into a vehicle (from the walk to its door), a trigger pulled counts once Vic sits: RT pulled as he opens the
//   door accelerates. Getting out, the same on foot (LT pulled as he climbs out aims).
// - A button held from one of these into another does nothing in the new one until let go (the trigger that fired as
//   Vic got into a car does not accelerate it), unless it means the same in both.
// - Cheat codes: typed with the PS2 button positions (Classic's), on foot or in a vehicle (setCheatButtons).
// The keyboard and mouse are left as they are. Classic (the default) is the Gamepad page's own button map.
#pragma once

#include <cstdint>

class PS2Runtime;

namespace vcs::modern
{
    // Gamepad page: Control scheme, Aim mode, Reload button, Analog pedals (called by input::registerSettings).
    void registerSettings();
    void install(PS2Runtime &runtime);

    // Gamepad > Control scheme is Modern.
    bool enabled();

    // The gamepad as read, sticks after the deadzones (and the swap / invert options).
    struct PadState
    {
        bool south = false, east = false, west = false, north = false;   // A B X Y (Cross Circle Square Triangle)
        bool lb = false, rb = false, l3 = false, r3 = false, back = false, start = false;
        bool up = false, down = false, left = false, right = false;
        float lt = 0.0f, rt = 0.0f; // 0..1
        float lx = 0.0f, ly = 0.0f; // the moving stick (down / right +)
        float rx = 0.0f, ry = 0.0f; // the camera stick
        bool scope = false;         // a first-person weapon view (sniper, rocket launcher, camera, binoculars) ...
        bool zoom = false;          // ... that zooms
        float gyroRate = 0.0f;      // gyro aim on: how fast the gamepad turns (rad/s)
    };

    // What the pad report gets from it.
    struct Result
    {
        uint16_t buttons = 0;     // PS2 buttons pressed (the vcs_input masks, active high)
        bool r1 = false;          // R1 is among them (free aim's target button)
        bool aimWant = false;     // free aim wanted (aim::Input::want for the gamepad)
        bool freeAimOn = false;   // free aim may be used at all (aim::Input::on)
        bool pressure = false;    // send the button pressures (report mode 0x79) ...
        uint8_t cross = 0, square = 0; // ... with these for Cross / Square (0..255: the game's value; the pedals)
        bool scopeSticks = false; // the scope turns by the right stick: it goes to the game as the left (its scope's)
    };

    // Game thread, at each pad read (the game reads three times a frame; the state machines step once per frame).
    Result translate(const PadState &pad, float pressPoint);

    // For tests and the F3 panel: the context the last read was in (foot, drive, air, menu, map, enter, exit, classic).
    const char *contextName();

    // Button prompts (game/vcs_prompts.cpp): the gamepad button (its name there: south, lt, dpad_l ...) that presses PS2
    // button `ps2` (the vcs_input masks) where a prompt shows it - `where` 0 on foot, 1 in a vehicle, 2 the pause menu,
    // 3 its map. nullptr: none does (the prompt keeps the PS2 button's usual place).
    const char *promptButton(int where, uint16_t ps2);

    // Cheat codes under Modern (game-internals.md 12a "Cheat codes"): the game's code checker sees the gamepad as
    // Classic would send it (the Gamepad page's button map) and the keyboard's bindings - never Modern's buttons, so
    // the codes are typed with the PS2 button positions everywhere, and nothing Modern presses by itself (a reload, the
    // gun raised again) lands in a code. Game thread, at each pad read while Modern is on: those buttons (the vcs_input
    // masks, active high). VCS_MODERN_CHEATS=0: the checker sees the game's pad, as before.
    void setCheatButtons(uint16_t classic);
}

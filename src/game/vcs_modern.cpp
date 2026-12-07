// See vcs_modern.h. Game facts used here: game-internals.md 12a (the pad, its pressure mode, the controls each action
// reads), 12c (aiming, the weapon slots), 6m (the pause menu's map).
#include "game/vcs_modern.h"

#include "game/vcs_aim.h"
#include "game/vcs_frontend.h"
#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"
#include "runtime/ps2_control.h"
#include "settings/settings.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace vcs::modern
{
    namespace
    {
        // DualShock 2 buttons, as vcs_input.cpp's
        constexpr uint16_t kSelect = 0x0001, kL3 = 0x0002, kR3 = 0x0004, kStart = 0x0008, kUp = 0x0010, kRight = 0x0020,
                           kDown = 0x0040, kLeft = 0x0080, kL2 = 0x0100, kR2 = 0x0200, kL1 = 0x0400, kR1 = 0x0800,
                           kTriangle = 0x1000, kCircle = 0x2000, kCross = 0x4000, kSquare = 0x8000;

        constexpr uint32_t kRamMask = 0x01FFFFFFu;
        constexpr uint32_t kPlayerPed = 0x004E4910u; // CWorld::Players[0].m_pPed
        constexpr uint32_t kPedVehicle = 0x480u, kPedState = 0x8C4u, kPedTarget = 0x820u;
        constexpr uint32_t kPedSlot = 0x789u;         // the current weapon slot (s8)
        constexpr uint32_t kPedWeapons = 0x574u;      // + slot x 0x1C: +4 type, +8 state (2 reloading), +0xC clip,
                                                      // +0x10 ammo (the clip included), +0x14 timer (CTimer ms)
        // ped states (+0x8C4; GTA VC's numbers, from 0x33 on VC's + 5): 0x18 / 0x19 walking to a car's / a boat's door,
        // 0x3B / 0x3E pulling a driver out, 0x3D getting in, 0x37 driving, 0x3F getting out
        constexpr uint32_t kStateDriving = 0x37u, kStateSeekCar = 0x18u, kStateSeekBoat = 0x19u, kStateCarjack = 0x3Bu,
                           kStateEnterCar = 0x3Du, kStateStealCar = 0x3Eu, kStateExitCar = 0x3Fu;
        constexpr uint32_t kPad0 = 0x005147A8u;       // CPad 0: +0x96 DisablePlayerControls (s16)
        constexpr uint32_t kModelInfos = 0x00486518u; // CModelInfo::ms_modelInfoPtrs; a vehicle's +0x54: its class
        constexpr uint32_t kWeaponInfo = 0x00712770u; // *(*(this) + 4) + type x 0x70: +0x10 reload ms, +0x14 clip size
        constexpr uint32_t kGameClock = 0x004CD104u;  // CTimer::m_snTimeInMilliseconds
        constexpr uint32_t kFrameCounter = 0x004CD124u;

        uint8_t *g_rdram = nullptr;
        uint32_t rd32(uint32_t a)
        {
            uint32_t v;
            std::memcpy(&v, g_rdram + (a & kRamMask), 4);
            return v;
        }
        int16_t rd16s(uint32_t a)
        {
            int16_t v;
            std::memcpy(&v, g_rdram + (a & kRamMask), 2);
            return v;
        }
        void wr32(uint32_t a, uint32_t v) { std::memcpy(g_rdram + (a & kRamMask), &v, 4); }
        bool inRam(uint32_t a) { return a >= 0x100000u && (a & kRamMask) < 0x01FFF000u; }

        // the settings
        std::atomic<bool> g_on{false};
        std::atomic<int> g_aimMode{0};   // 0 Hybrid, 1 lock-on, 2 free aim
        std::atomic<int> g_reload{0};    // 0 X (Square), 1 B (Circle), 2 off
        std::atomic<bool> g_pedals{true};

        enum class Ctx : uint8_t
        {
            Classic, // the PS2's layout
            Foot,
            Drive,   // car, bike, quad, boat, jet ski
            Air,     // helicopters, planes (and the hovercraft, which the game counts as one)
            Menu,    // the pause menu: B back (Triangle), Y Circle
            Map,     // ... on its map page
            Enter,   // walking to a vehicle's door and getting in: the triggers do nothing yet, and count in the vehicle
            Exit,    // getting out: the same, on foot
        };
        const char *ctxName(Ctx c)
        {
            switch (c)
            {
            case Ctx::Foot: return "foot";
            case Ctx::Drive: return "drive";
            case Ctx::Air: return "air";
            case Ctx::Menu: return "menu";
            case Ctx::Map: return "map";
            case Ctx::Enter: return "enter";
            case Ctx::Exit: return "exit";
            default: return "classic";
            }
        }
        std::atomic<Ctx> g_lastCtx{Ctx::Classic};

        // vehicle classes (the model info's +0x54, game-internals.md 12): 0 car, 1 boat, 2 jet ski, 4 helicopter,
        // 5 plane (the biplane, the hovercraft), 6 motorbike, 8 bicycle, 9 quad
        Ctx vehicleCtx(uint32_t vehicle)
        {
            const int16_t model = rd16s(vehicle + 0x56);
            const uint32_t table = rd32(kModelInfos);
            if (model <= 0 || model > 4000 || !inRam(table))
                return Ctx::Drive;
            const uint32_t mi = rd32(table + static_cast<uint32_t>(model) * 4u);
            if (!inRam(mi))
                return Ctx::Drive;
            const uint8_t cls = g_rdram[(mi + 0x54u) & kRamMask];
            return cls == 4 || cls == 5 ? Ctx::Air : Ctx::Drive;
        }

        Ctx context()
        {
            if (!g_rdram)
                return Ctx::Classic;
            if (frontend::open())
                return frontend::mapShown() ? Ctx::Map : Ctx::Menu;
            const uint32_t ped = rd32(kPlayerPed);
            if (!inRam(ped))
                return Ctx::Classic;
            // the game holding the controls (cutscenes, shop menus, the game's own prompts): the PS2's buttons
            if (rd16s(kPad0 + 0x96) != 0)
                return Ctx::Classic;
            const uint32_t state = rd32(ped + kPedState);
            if (state == kStateSeekCar || state == kStateSeekBoat)
                return Ctx::Enter;
            const uint32_t vehicle = rd32(ped + kPedVehicle);
            if (!vehicle)
                return Ctx::Foot;
            if (!inRam(vehicle))
                return Ctx::Classic;
            if (state == kStateEnterCar || state == kStateCarjack || state == kStateStealCar)
                return Ctx::Enter;
            if (state == kStateExitCar)
                return Ctx::Exit;
            if (state != kStateDriving)
                return aim::aiming() ? Ctx::Foot : Ctx::Classic; // a passenger: a script's free aim fires as on foot
            return vehicleCtx(vehicle);
        }

        // the gamepad's inputs
        enum Phys
        {
            A, B, X, Y, LB, RB, L3, R3, Back, Start, Up, Down, Left, Right, LT, RT, PhysCount
        };

        // The PS2 buttons a gamepad input presses in a context (LT / RT as pressed past the press point).
        uint16_t mapping(Ctx ctx, int p)
        {
            static constexpr uint16_t classic[PhysCount] = {kCross, kCircle, kSquare, kTriangle, kL1, kR1, kL3, kR3,
                                                             kSelect, kStart, kUp, kDown, kLeft, kRight, kL2, kR2};
            switch (ctx)
            {
            case Ctx::Foot:
                switch (p)
                {
                case LT: return kR1;     // aim (free aim's own handling on top: Result::aimWant)
                case RT: return kCircle; // fire / attack
                case RB: return kR1;     // the PS2's lock-on, never free aim
                case Left: return kL2;   // previous weapon (locked on: the previous target)
                case Right: return kR2;  // next weapon
                default: return classic[p];
                }
            case Ctx::Drive:
                switch (p)
                {
                case RT: return kCross;   // accelerate (a pressure: Result::cross)
                case LT: return kSquare;  // brake / reverse
                case A: return kR1;       // handbrake
                case RB: return kCircle;  // shoot (drive-by, the vehicle's guns; a bike's straight ahead)
                case X: return kL2;       // look left (both: behind)
                case B: return kR2;       // look right
                default: return classic[p]; // Y exit, LB radio, L3 horn, R3 sub-missions, Back camera, the D-pad
                }
            case Ctx::Air:
                switch (p)
                {
                case RT: return kCross;   // up / throttle
                case LT: return kSquare;  // down
                case LB: return kL2;      // turn left
                case RB: return kR2;      // turn right
                case A: return kR1;       // (the game's R1 there: the second weapon)
                case X: return kL1;       // (L1)
                default: return classic[p]; // B fires (Circle), Y exits
                }
            case Ctx::Menu:
            case Ctx::Map:
                switch (p)
                {
                case B: return kTriangle; // back
                case Y: return kCircle;
                case LT: return ctx == Ctx::Map ? kL1 : classic[p]; // the map: zoom out / in
                case RT: return ctx == Ctx::Map ? kR1 : classic[p];
                default: return classic[p];
                }
            case Ctx::Enter:
            case Ctx::Exit:
                return p == LT || p == RT ? 0 : classic[p];
            default:
                return classic[p];
            }
        }

        // a held input keeps the context it was pressed in; in another context it is dead until let go, unless it
        // means the same there - or it is a trigger pulled while getting in (out), which counts once in the vehicle (on
        // foot): RT pulled while Vic opens the door accelerates as soon as he sits
        bool carries(Ctx from, Ctx to, int p)
        {
            if (mapping(from, p) == mapping(to, p))
                return true;
            const bool trigger = p == LT || p == RT;
            return trigger && ((from == Ctx::Enter && (to == Ctx::Drive || to == Ctx::Air)) || (from == Ctx::Exit && to == Ctx::Foot));
        }
        struct Latch
        {
            bool held = false;
            Ctx ctx = Ctx::Classic;
        };
        Latch g_latch[PhysCount];

        // Hybrid aim (once per game frame)
        enum class AimPhase
        {
            Idle,
            Locking, // LT held: the game's lock-on
            Free,    // free aim until LT is let go
        };
        AimPhase g_aim = AimPhase::Idle;
        int g_aimFrames = 0;
        uint32_t g_frame = 0;
        bool g_reloadWas = false;
        int g_kick = -1; // game frames since a manual reload began (-1: none): the fire button held for the animation
        constexpr int kNoTargetFrames = 8;     // LT held this long with nothing locked on: free aim
        constexpr float kStickBreak = 0.45f;   // the right stick past this while locked on: free aim
        constexpr float kGyroBreak = 1.2f;     // ... or the gamepad turned this fast (rad/s, ~70 degrees a second)

        bool lockedOn(uint32_t ped) { return rd32(ped + kPedTarget) != 0; }

        // X (or B) pressed while aiming with a gun: the game's reload - the state and timer it sets itself when the clip
        // runs out (FireFromCar / FireInstantHit, game-internals.md 12c); the weapon's update fills the clip once the
        // timer passes. The animation is the ped attack's (FUN_001D26C8, CPed::Attack): it starts the gun's reload
        // animation when it runs with the weapon reloading - when the fire button is held as the clip runs out. So the
        // fire button is held for the game a few frames from the reload's start (kickFrames), as a player holding it
        // would: Attack runs, finds the gun reloading and plays the animation, which then plays out by itself.
        struct Gun
        {
            uint32_t at = 0; // the weapon's slot
            uint32_t type = 0, clip = 0, clipSize = 0, reloadMs = 0;
        };
        bool reloadable(uint32_t ped, Gun &g)
        {
            const int8_t slot = static_cast<int8_t>(g_rdram[(ped + kPedSlot) & kRamMask]);
            if (slot < 0 || slot > 9)
                return false;
            g.at = ped + kPedWeapons + static_cast<uint32_t>(slot) * 0x1Cu;
            g.type = rd32(g.at + 4);
            const uint32_t state = rd32(g.at + 8), ammo = rd32(g.at + 0x10);
            g.clip = rd32(g.at + 0xC);
            const uint32_t infos = rd32(kWeaponInfo);
            if (!inRam(infos) || !inRam(rd32(infos + 4)) || g.type > 60)
                return false;
            const uint32_t info = rd32(infos + 4) + g.type * 0x70u;
            g.reloadMs = rd32(info + 0x10);
            g.clipSize = rd32(info + 0x14);
            return state != 2 && g.clipSize > 1 && g.clip < g.clipSize && ammo > g.clip && g.reloadMs <= 10000;
        }
        void startReload(const Gun &g)
        {
            wr32(g.at + 8, 2);
            wr32(g.at + 0x14, rd32(kGameClock) + g.reloadMs);
            std::fprintf(stderr, "[modern] reload: weapon %u, clip %u of %u, %u ms\n", g.type, g.clip, g.clipSize, g.reloadMs);
        }
        // VCS_MODERN_RELOAD_KICK=<frames>: how long the fire button is held for the animation (0: no animation)
        int kickFrames()
        {
            static const int n = [] {
                const char *e = std::getenv("VCS_MODERN_RELOAD_KICK");
                return e && *e ? std::clamp(std::atoi(e), 0, 60) : 3;
            }();
            return n;
        }

        // ---- cheat codes (game-internals.md 12a "Cheat codes") ----
        // FUN_002850D8(CPad *): once a frame (CGame::Process, through FUN_002850B0 with pad 0) it hands each new press of
        // a code button to the checker FUN_00283C60, which keeps the last 12 in the pad (+0xA5) and runs the code they
        // spell. Under Modern it is handed a copy of pad 0 instead (kShadowPad), its code buttons as Classic would have
        // pressed them; the copy keeps a list of its own, and pad 0's stops growing.
        constexpr uint32_t kCheatFeeder = 0x002850D8u;
        // guest memory: the EE kernel's area below the game, unused (all zero in play: the copy's list starts empty;
        // free aim has 0x60000, the prompts' glyph table 0x61000)
        constexpr uint32_t kShadowPad = 0x00068000u;
        constexpr uint32_t kPadSize = 0xD4u, kCodeList = 0xA5u, kCodeListEnd = 0xB1u, kOldState = 0x30u;
        struct CodeField
        {
            uint32_t at;   // NewState field (s16); OldState kOldState later
            uint16_t mask; // its button
        };
        // the buttons the feeder reads: L1, R1, the D-pad (+0x12.. or, with the global at 0x487A5C set, +0x1A..: both
        // filled), Square, Triangle, Cross, Circle
        constexpr CodeField kCodeFields[] = {{0x0A, kL1},   {0x0E, kR1},     {0x12, kUp},       {0x14, kDown},
                                             {0x16, kLeft}, {0x18, kRight},  {0x1A, kUp},       {0x1C, kDown},
                                             {0x1E, kLeft}, {0x20, kRight},  {0x26, kSquare},   {0x28, kTriangle},
                                             {0x2A, kCross}, {0x2C, kCircle}};
        PS2Runtime::RecompiledFunction g_origCheatFeeder = nullptr;
        std::atomic<uint32_t> g_cheatButtons{0}; // the last read's (setCheatButtons)
        uint16_t g_cheatPrev = 0;                // the buttons the feeder saw last frame (game thread)

        void wr16(uint32_t a, uint16_t v) { std::memcpy(g_rdram + (a & kRamMask), &v, 2); }

        PS2_GUEST_CC void cheatFeeder(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            if (g_on.load(std::memory_order_relaxed) && GPR_U32(ctx, 4) == kPad0)
            {
                uint8_t *shadow = g_rdram + kShadowPad;
                const uint8_t *pad = g_rdram + kPad0;
                std::memcpy(shadow, pad, kCodeList);
                std::memcpy(shadow + kCodeListEnd, pad + kCodeListEnd, kPadSize - kCodeListEnd);
                const uint16_t now = static_cast<uint16_t>(g_cheatButtons.load(std::memory_order_relaxed));
                for (const CodeField &f : kCodeFields)
                {
                    wr16(kShadowPad + f.at, (now & f.mask) ? 255 : 0);
                    wr16(kShadowPad + f.at + kOldState, (g_cheatPrev & f.mask) ? 255 : 0);
                }
                g_cheatPrev = now;
                SET_GPR_U32(ctx, 4, kShadowPad);
            }
            else
                g_cheatPrev = 0;
            g_origCheatFeeder(rdram, ctx, runtime);
        }
    }

    bool enabled() { return g_on.load(std::memory_order_relaxed); }

    void setCheatButtons(uint16_t classic) { g_cheatButtons.store(classic, std::memory_order_relaxed); }

    const char *promptButton(int where, uint16_t ps2)
    {
        static constexpr const char *kNames[PhysCount] = {"south", "east", "west", "north", "lb", "rb", "ls", "rs", "back",
                                                          "start", "dpad_u", "dpad_d", "dpad_l", "dpad_r", "lt", "rt"};
        static constexpr Ctx kWhere[4] = {Ctx::Foot, Ctx::Drive, Ctx::Menu, Ctx::Map};
        if (where < 0 || where > 3 || !ps2)
            return nullptr;
        // the triggers first: LT, not RB, is the aim a prompt names
        static constexpr int kOrder[PhysCount] = {LT, RT, A, B, X, Y, LB, RB, L3, R3, Back, Start, Up, Down, Left, Right};
        for (int p : kOrder)
            if (mapping(kWhere[where], p) == ps2)
                return kNames[p];
        return nullptr;
    }
    const char *contextName() { return ctxName(g_lastCtx.load(std::memory_order_relaxed)); }

    Result translate(const PadState &pad, float pressPoint)
    {
        Result r;
        const Ctx ctx = context();
        g_lastCtx.store(ctx, std::memory_order_relaxed);
        const bool pedals = g_pedals.load(std::memory_order_relaxed) && (ctx == Ctx::Drive || ctx == Ctx::Air);
        // pedals count from a touch; elsewhere the triggers are buttons at the press point
        const float pedalStart = 0.04f;
        bool down[PhysCount] = {pad.south, pad.east, pad.west, pad.north, pad.lb, pad.rb, pad.l3, pad.r3, pad.back,
                                pad.start, pad.up, pad.down, pad.left, pad.right, pad.lt > pressPoint, pad.rt > pressPoint};
        const bool triggerTouched[2] = {pad.lt > pedalStart, pad.rt > pedalStart};

        uint16_t buttons = 0;
        for (int p = 0; p < PhysCount; ++p)
        {
            const bool isTrigger = p == LT || p == RT;
            const bool held = isTrigger ? (down[p] || triggerTouched[p - LT]) : down[p];
            Latch &l = g_latch[p];
            if (!held)
            {
                l.held = false;
                continue;
            }
            if (!l.held)
            {
                l.held = true;
                l.ctx = ctx;
            }
            if (l.ctx != ctx)
            {
                if (!carries(l.ctx, ctx, p))
                    continue; // held over from somewhere it meant something else
                if (l.ctx == Ctx::Enter || l.ctx == Ctx::Exit)
                    l.ctx = ctx; // the vehicle's (the street's) now
            }
            const uint16_t mask = mapping(ctx, p);
            if (isTrigger && pedals && (mask == kCross || mask == kSquare))
            {
                // an analog pedal: its value as the game's pressure, 0..255 (the car's input divides by 255)
                const float t = std::clamp(((p == LT ? pad.lt : pad.rt) - pedalStart) / (1.0f - pedalStart), 0.0f, 1.0f);
                const uint8_t v = static_cast<uint8_t>(std::lround(t * 255.0f));
                if (v == 0)
                    continue;
                (mask == kCross ? r.cross : r.square) = std::max(mask == kCross ? r.cross : r.square, v);
                buttons |= mask;
                continue;
            }
            if (isTrigger && !down[p])
                continue;
            buttons |= mask;
        }
        r.pressure = pedals;

        // on foot: aiming (LT) with a gun - free aim by the aim mode; X / B reloads
        const int aimMode = g_aimMode.load(std::memory_order_relaxed);
        r.freeAimOn = aimMode != 1;
        const uint32_t frame = g_rdram ? rd32(kFrameCounter) : 0;
        const bool newFrame = frame != g_frame;
        g_frame = frame;
        const uint32_t ped = g_rdram ? rd32(kPlayerPed) : 0;
        const bool aimHeld = ctx == Ctx::Foot && (buttons & kR1) && down[LT] && g_latch[LT].ctx == Ctx::Foot;
        const bool gun = aimHeld && inRam(ped) && aim::gunInHand();
        if (!gun)
        {
            g_aim = AimPhase::Idle;
            g_aimFrames = 0;
        }
        else if (newFrame)
        {
            if (g_aim == AimPhase::Idle)
            {
                g_aim = AimPhase::Locking;
                g_aimFrames = 0;
            }
            if (g_aim == AimPhase::Locking)
            {
                ++g_aimFrames;
                if (aimMode == 2)
                    g_aim = AimPhase::Free;
                else if (aimMode == 0)
                {
                    // (or a deliberate turn of the gamepad with gyro aim on)
                    const bool stick = std::hypot(pad.rx, pad.ry) > kStickBreak || pad.gyroRate > kGyroBreak;
                    if (stick || (g_aimFrames >= kNoTargetFrames && !lockedOn(ped)))
                        g_aim = AimPhase::Free;
                }
            }
        }
        r.aimWant = gun && g_aim == AimPhase::Free;

        const int reloadButton = g_reload.load(std::memory_order_relaxed);
        if (gun && reloadButton != 2)
        {
            const bool press = reloadButton == 0 ? pad.west : pad.east;
            // the button is the reload while aiming, not a jump / an attack (RT still fires)
            buttons &= static_cast<uint16_t>(~(reloadButton == 0 ? kSquare : (down[RT] ? 0 : kCircle)));
            Gun g;
            if (press && !g_reloadWas && newFrame && g_kick < 0 && reloadable(ped, g))
            {
                startReload(g);
                g_kick = 0;
            }
            if (newFrame)
                g_reloadWas = press;
        }
        else if (newFrame)
            g_reloadWas = reloadButton == 0 ? pad.west : pad.east;
        // the reload's animation: fire held for the game a few frames (none once he stops aiming)
        if (!gun)
            g_kick = -1;
        else if (g_kick >= 0)
        {
            if (newFrame && ++g_kick > kickFrames())
                g_kick = -1;
            else if (g_kick < kickFrames())
                buttons |= kCircle;
        }

        // a scope (the snipers, the rocket launcher, the camera; vcs_input.cpp turns it with the right stick): the left
        // stick up / down zooms in / out (Square / Cross, the game's SNZI / SNZO), as GTA V's
        if (ctx == Ctx::Foot && pad.scope)
        {
            r.scopeSticks = true;
            if (pad.zoom && pad.ly < -0.5f)
                buttons |= kSquare;
            else if (pad.zoom && pad.ly > 0.5f)
                buttons |= kCross;
        }

        r.buttons = buttons;
        r.r1 = (buttons & kR1) != 0;
        return r;
    }

    void registerSettings()
    {
        using settings::Type;
        settings::Spec s;
        const std::string kPad = "Gamepad";

        s = {};
        s.key = "pad.scheme";
        s.page = kPad;
        s.section = "Control scheme";
        s.label = "Control scheme";
        s.help = "Classic: the PS2's buttons, mapped below. Modern: the newer GTAs' layout - on foot LT aims and RT fires, "
                 "the D-pad's left / right change weapon; driving RT accelerates and LT brakes (as far as the trigger is "
                 "pulled), A is the handbrake, RB shoots, X / B look left / right; the map zooms with LT / RT.";
        s.type = Type::Choice;
        s.choices = {{"Classic (PS2)", 0}, {"Modern (GTA V / VI)", 1}};
        s.defaultValue = 0;
        s.env = "VCS_PAD_SCHEME";
        s.onChange = [](int v) { g_on.store(v == 1); };
        settings::add(s);

        auto modernOff = [] { return settings::value("pad.scheme") != 1; };

        s = {};
        s.key = "pad.modern_aim";
        s.page = kPad;
        s.section = "Control scheme";
        s.label = "Aim mode";
        s.help = "Modern, with a gun and LT held. Hybrid: it locks on to the nearest person, as on the PS2; push the right "
                 "stick (or have no one to lock on to) and it turns into free aim with the game's circle, as in GTA San "
                 "Andreas. Lock-on: always locks on. Free aim: always aims where the right stick points.";
        s.type = Type::Choice;
        s.choices = {{"Hybrid", 0}, {"Lock-on", 1}, {"Free aim", 2}};
        s.defaultValue = 0;
        s.onChange = [](int v) { g_aimMode.store(v); };
        s.locked = modernOff;
        s.lockedValue = 0;
        s.lockedNote = "(Modern controls only)";
        settings::add(s);

        s = {};
        s.key = "pad.modern_reload";
        s.page = kPad;
        s.section = "Control scheme";
        s.label = "Reload";
        s.help = "Modern: reloads the gun while aiming (LT held), when its clip isn't full. X / Square, or B / Circle as in "
                 "GTA V; off leaves reloading to the game (when the clip runs out).";
        s.type = Type::Choice;
        s.choices = {{"X / Square", 0}, {"B / Circle", 1}, {"Off", 2}};
        s.defaultValue = 0;
        s.onChange = [](int v) { g_reload.store(v); };
        s.locked = modernOff;
        s.lockedValue = 0;
        s.lockedNote = "(Modern controls only)";
        settings::add(s);

        s = {};
        s.key = "pad.analog_pedals";
        s.page = kPad;
        s.section = "Control scheme";
        s.label = "Analog pedals";
        s.help = "Modern: RT / LT accelerate and brake as far as they are pulled (the game's pressure-sensitive buttons). "
                 "Off: all or nothing past the trigger press point, as the PS2's buttons.";
        s.type = Type::Toggle;
        s.defaultValue = 1;
        s.onChange = [](int v) { g_pedals.store(v != 0); };
        s.locked = modernOff;
        s.lockedValue = 1;
        s.lockedNote = "(Modern controls only)";
        settings::add(s);
    }

    void install(PS2Runtime &runtime)
    {
        g_rdram = runtime.memory().getRDRAM();
        if (const char *e = std::getenv("VCS_MODERN_CHEATS"); e && e[0] == '0')
            std::fprintf(stderr, "[modern] cheat codes: the game's pad (VCS_MODERN_CHEATS=0)\n");
        else if ((g_origCheatFeeder = runtime.lookupFunction(kCheatFeeder)))
            runtime.replaceFunction(kCheatFeeder, &cheatFeeder);
        // modern -> ok scheme= ctx= aim= (tests)
        ps2control::addCommand("modern", [](const std::string &, ps2control::Reply reply) {
            char buf[160];
            std::snprintf(buf, sizeof(buf), "ok scheme=%s ctx=%s aim=%s", enabled() ? "modern" : "classic", contextName(),
                          g_aim == AimPhase::Free ? "free" : g_aim == AimPhase::Locking ? "locking" : "idle");
            reply(buf);
        });
    }
}

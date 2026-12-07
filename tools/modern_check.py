#!/usr/bin/env python3
"""Modern gamepad controls check (Gamepad > Control scheme: Modern; src/game/vcs_modern.cpp, docs/CONTROLS.md): the
gamepad set from the control channel (`gamepad ...`), each control checked in the pad report and in the game's memory.

    python tools/modern_check.py [OUT] [--port N]

On foot: the D-pad's right changes weapon, RT fires, LT with nobody near goes into free aim, X while aiming reloads
(with the game's reload animation, then aiming again), the gyro turns the free aim, LT locks on to a man ahead and the
right stick then turns it into free aim (Hybrid), the back grip L4 is L3. A sniper's scope: the right stick turns it, the
left zooms, the gyro turns it. Driving: the pressure mode (0x79) and the pedals' values as the game reads them (CPad), a
half-pulled RT accelerating slower than a full one, LT braking, A / RB / X / B as handbrake / shoot / look left / right, a
trigger held from the car onto the street dead until let go, RT pulled while Vic gets in accelerating once he sits. A
bike: RB fires. A helicopter: RT climbs, LB turns. The pause menu: B is Triangle (back); its map: LT / RT as L1 / R1. The
button prompts: Modern's buttons. Cheat codes: typed by the PS2's buttons (Classic's) on foot and driving, the game's
own code list left alone; Classic as before. A hidden run from the rig's card copy (never the player's card).
OUT: build/modern/<date-time>.
"""
import argparse
import math
import os
import re
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import rig  # noqa: E402

ROOT = rig.ROOT
L3, L2, R2, L1, R1, TRI, CIRCLE, CROSS, SQUARE, START = 0x2, 0x100, 0x200, 0x400, 0x800, 0x1000, 0x2000, 0x4000, 0x8000, 0x8
PAD0 = 0x5147A8           # CPad 0: +0x2A Cross, +0x26 Square (0..255, the pedals' values)
PED_SLOT, PED_TARGET, PED_WEAPONS = 0x789, 0x820, 0x574
CAM = 0x6F44D0 + 0x70      # Cams[0]; the active one: Check.acam (+0 mode, +0x78 pitch, +0x7C heading)
ZOOM = 0x487E2C            # the FOV a zooming scope eases toward
CLOCK = 0x4CD104           # CTimer ms
SHADOW_PAD = 0x68000       # the copy of CPad 0 the cheat code checker sees under Modern (+0xA5: its code list)


class Check:
    def __init__(self, out, port):
        self.out = out
        self.port = port
        self.results = []
        self.g = None

    def ok(self, name, cond, detail=""):
        self.results.append((name, bool(cond), detail))
        print("%-4s %s %s" % ("ok" if cond else "FAIL", name, detail), flush=True)
        return cond

    def setting(self, key, value=None):
        r = self.g.cmd("setting %s%s" % (key, "" if value is None else " %s" % value))
        return r.split(" ", 1)[1] if r.startswith("ok ") else r

    def pad(self):
        self.g.wait_frames(3)
        d = dict(re.findall(r"(\w+)=([0-9a-f]+)", self.g.cmd("padstate")))
        return {k: int(v, 16) if k in ("buttons", "mode") else int(v) for k, v in d.items()}

    def modern(self):
        return dict(re.findall(r"(\w+)=(\w+)", self.g.cmd("modern")))

    def gp(self, name, value):
        self.g.cmd("gamepad %s %s" % (name, value))

    def tap(self, name, hold=0.15):
        self.gp(name, 1)
        time.sleep(hold)
        self.gp(name, 0)
        time.sleep(0.2)

    def ped(self):
        return self.g.player()[0]

    def weapon(self):
        """(slot, type, state, clip, ammo) of Vic's weapon in hand."""
        ped = self.ped()
        slot = self.g.peek(ped + PED_SLOT, 1)[0]
        w = ped + PED_WEAPONS + slot * 0x1C
        _, type_, state, clip, ammo = [int.from_bytes(self.g.peek(w + 4 * i, 4), "little") for i in range(5)]
        return slot, type_, state, clip, ammo

    def target_kind(self):
        t = self.g.u32(self.ped() + PED_TARGET)
        return (self.g.u32(t + 0x48) & 0xE) if t else 0

    def acam(self):
        """The active CCam (TheCamera + 0x70 + ActiveCam x 0x270)."""
        return 0x6F44D0 + 0x70 + self.g.peek(0x6F44D0 + 0x50, 1)[0] * 0x270

    def cpad(self, off):
        v = int.from_bytes(self.g.peek(PAD0 + off, 2), "little")
        return v - 0x10000 if v >= 0x8000 else v

    def vehicle(self):
        return self.g.u32(self.ped() + 0x480)

    def speed(self):
        vx, vy, vz = self.g.peekf(self.vehicle() + 0x140, 3)
        return math.sqrt(vx * vx + vy * vy + vz * vz)

    def forward_speed(self):
        """The velocity along the car's nose (negative: reversing)."""
        v, (fx, fy, fz) = self.vehicle(), self.g.peekf(self.vehicle() + 0x10, 3)
        vx, vy, vz = self.g.peekf(v + 0x140, 3)
        return vx * fx + vy * fy + vz * fz

    def ped_ahead(self, ahead):
        S = rig.Scm
        ped = self.ped()
        (px, py), (fx, fy) = self.g.peekf(ped + 0x30, 2), self.g.peekf(ped + 0x10, 2)
        n = math.hypot(fx, fy) or 1.0
        x, y = px + fx / n * ahead, py + fy / n * ahead
        self.g.scm(S.op(S.REQUEST_MODEL, S.i(55)) + S.op(S.LOAD_ALL_MODELS_NOW) +
                   S.op(S.CREATE_CHAR, S.i(4), S.i(55), S.f(x), S.f(y), S.f(-100.0), S.LOCAL0))

    def give(self, weapon, ammo=200):
        self.g.scm(rig.Scm.op(rig.Scm.GIVE_WEAPON_TO_CHAR, rig.Scm.PLAYER, rig.Scm.i(weapon), rig.Scm.i(ammo)))
        time.sleep(1.0)

    # ---- on foot ----
    def foot(self):
        g = self.g
        for _ in range(20):  # (the game holds the controls a moment after a teleport)
            if self.modern().get("ctx") == "foot":
                break
            time.sleep(0.25)
        self.ok("context on foot", self.modern().get("ctx") == "foot", str(self.modern()))
        self.give(19)  # a pistol, in his hand

        slot0 = self.weapon()[0]
        self.gp("right", 1)
        p = self.pad()
        self.gp("right", 0)
        time.sleep(1.0)
        slot1 = self.weapon()[0]
        self.ok("D-pad right: next weapon (R2)", p["buttons"] & R2 and slot1 != slot0, "buttons %04x slot %d -> %d" % (p["buttons"], slot0, slot1))
        self.give(19)

        _, _, _, clip0, _ = self.weapon()
        self.gp("rt", 1)
        p = self.pad()
        time.sleep(1.2)
        self.gp("rt", 0)
        time.sleep(0.5)
        _, type_, _, clip1, _ = self.weapon()
        self.ok("RT fires (Circle)", p["buttons"] & CIRCLE and clip1 < clip0, "buttons %04x, weapon %d clip %d -> %d" % (p["buttons"], type_, clip0, clip1))

        # LT with nobody near: the lock-on finds nothing, free aim (Hybrid)
        self.gp("lt", 1)
        time.sleep(1.2)
        m, active = self.modern(), int(dict(re.findall(r"(\w+)=(\d+)", g.cmd("aimstate"))).get("active", 0))
        self.ok("LT, nobody near: free aim", m.get("aim") == "free" and active == 1 and self.target_kind() == 8,
                "%s active %d target kind %d" % (m, active, self.target_kind()))

        # X while aiming: the reload, with its animation (CPed::Attack starts it and notes the time at ped + 0x6D4)
        _, _, _, clip, _ = self.weapon()
        ped = self.ped()
        t0 = g.u32(CLOCK)
        self.tap("x")
        st = self.weapon()
        p = self.pad()
        self.ok("X while aiming: reload starts, no jump", st[2] == 2 and not p["buttons"] & SQUARE, "state %d clip %d, buttons %04x" % (st[2], st[3], p["buttons"]))
        anim = g.u32(ped + 0x6D4)
        self.ok("... with the reload animation", t0 <= anim <= t0 + 1000, "animation started %d, X at %d" % (anim, t0))
        time.sleep(2.0)
        st = self.weapon()
        self.ok("... the clip is full again", st[2] != 2 and st[3] > clip, "clip %d -> %d" % (clip, st[3]))
        active = int(dict(re.findall(r"(\w+)=(\d+)", g.cmd("aimstate"))).get("active", 0))
        self.ok("... and he aims again (free aim)", active == 1 and g.u32(ped + 0x8C4) == 0x16,
                "active %d ped state 0x%x" % (active, g.u32(ped + 0x8C4)))

        # gyro aim: turning the gamepad left turns the free aim left
        self.setting("pad.gyro", 1)
        beta0 = g.peekf(self.acam() + 0x7C, 1)[0]
        self.gp("gyro_yaw", 1.5)
        time.sleep(0.5)
        self.gp("gyro_yaw", 0)
        time.sleep(0.3)
        turned = math.remainder(g.peekf(self.acam() + 0x7C, 1)[0] - beta0, 2 * math.pi)
        self.setting("pad.gyro", 0)
        self.ok("gyro aim turns the free aim", turned > 0.3, "the camera turned %.2f rad" % turned)
        self.gp("lt", 0)
        time.sleep(1.0)

        # Hybrid: a man ahead - LT locks on to him; the right stick turns it into free aim
        self.ped_ahead(3.0)
        time.sleep(1.5)
        self.gp("lt", 1)
        time.sleep(0.8)
        kind, m = self.target_kind(), self.modern()
        self.ok("LT, a man ahead: locked on to him", kind == 6 and m.get("aim") == "locking", "target kind %d %s" % (kind, m))
        self.gp("rx", 1)
        time.sleep(0.6)
        self.gp("rx", 0)
        time.sleep(0.5)
        kind, m = self.target_kind(), self.modern()
        self.ok("... the right stick: free aim", kind == 8 and m.get("aim") == "free", "target kind %d %s" % (kind, m))
        self.gp("lt", 0)
        time.sleep(1.0)
        self.ok("LT let go: no aim", self.modern().get("aim") == "idle" and self.target_kind() == 0, str(self.modern()))

        # the back grip L4: the left stick's click (its default)
        self.gp("l4", 1)
        p = self.pad()
        self.gp("l4", 0)
        self.ok("back grip L4: L3", p["buttons"] & L3, "buttons %04x" % p["buttons"])

    # ---- a scope ----
    def scope(self):
        g = self.g
        self.give(30)  # the sniper rifle
        self.gp("lt", 1)
        time.sleep(1.0)
        mode = g.u32(self.acam()) & 0xFFFF
        a0 = g.peekf(self.acam() + 0x78, 1)[0]
        self.gp("ry", -0.8)
        time.sleep(0.5)
        self.gp("ry", 0)
        b0 = g.peekf(self.acam() + 0x7C, 1)[0]
        self.gp("lx", 0.8)  # the left stick: no turn
        time.sleep(0.5)
        self.gp("lx", 0)
        a1, b1 = g.peekf(self.acam() + 0x78, 2)
        self.ok("the scope: the right stick up looks up, the left stick does not turn it", mode == 7 and a1 > a0 + 0.1 and abs(b1 - b0) < 0.02,
                "mode %d pitch %.3f -> %.3f heading %.3f -> %.3f" % (mode, a0, a1, b0, b1))
        f0 = g.peekf(ZOOM, 1)[0]
        self.gp("ly", -1)
        p = self.pad()
        time.sleep(0.8)
        self.gp("ly", 0)
        f1 = g.peekf(ZOOM, 1)[0]
        self.gp("ly", 1)
        q = self.pad()
        time.sleep(0.8)
        self.gp("ly", 0)
        f2 = g.peekf(ZOOM, 1)[0]
        self.ok("... the left stick zooms (up Square in, down Cross out)", p["buttons"] & SQUARE and q["buttons"] & CROSS and f1 < f0 - 10 and f2 > f1 + 10,
                "buttons %04x / %04x zoom %.1f -> %.1f -> %.1f" % (p["buttons"], q["buttons"], f0, f1, f2))
        self.setting("pad.gyro", 1)
        b0 = g.peekf(self.acam() + 0x7C, 1)[0]
        self.gp("gyro_yaw", -1.0)
        time.sleep(0.5)
        self.gp("gyro_yaw", 0)
        time.sleep(0.2)
        turned = math.remainder(g.peekf(self.acam() + 0x7C, 1)[0] - b0, 2 * math.pi)
        self.setting("pad.gyro", 0)
        self.ok("... the gyro turns it (right)", turned < -0.1, "heading turned %.2f rad" % turned)
        self.gp("lt", 0)
        time.sleep(1.0)

    # ---- driving ----
    def drive(self):
        g = self.g
        g.teleport(575.0, 175.0, -100.0, 0.0)
        time.sleep(2.0)
        g.spawn_car(211)
        time.sleep(2.5)
        self.ok("context driving", self.modern().get("ctx") == "drive", str(self.modern()))

        def accel(value, seconds):
            self.gp("rt", value)
            p = self.pad()
            cross = self.cpad(0x2A)
            time.sleep(seconds)
            v = self.speed()
            self.gp("rt", 0)
            return p, cross, v

        def stop():
            self.gp("a", 1)
            self.gp("lt", 1)
            time.sleep(2.0)
            self.gp("lt", 0)
            self.gp("a", 0)
            time.sleep(0.5)
            g.teleport(575.0, 175.0, -100.0, 0.0)  # (out of the car: warp back in a new one)
            time.sleep(1.0)
            g.spawn_car(211)
            time.sleep(2.0)

        p, cross, _ = accel(0.35, 0.3)
        self.ok("RT a third: pressure mode, the game reads a third", p.get("mode") == 0x79 and 70 <= cross <= 100,
                "mode %02x byte %d, CPad Cross %d" % (p.get("mode", 0), p.get("cross", 0), cross))
        stop()
        # (full throttle spins the wheels from a standstill: the speeds are far from proportional)
        p, cross, slow = accel(0.2, 1.5)
        stop()
        p, cross, fast = accel(1.0, 1.5)
        self.ok("RT full: the game reads 255", cross == 255, "CPad Cross %d" % cross)
        self.ok("a fifth of RT accelerates slower", fast > 0.05 and slow < fast * 0.75, "speed %.3f vs %.3f" % (slow, fast))

        v0 = self.forward_speed()
        self.gp("lt", 1)
        p = self.pad()
        square = self.cpad(0x26)
        time.sleep(0.6)
        v = self.forward_speed()
        self.gp("lt", 0)
        self.ok("LT brakes (Square, 255)", p["buttons"] & SQUARE and square == 255 and v < v0 * 0.7,
                "CPad Square %d forward speed %.3f -> %.3f" % (square, v0, v))

        for name, want, what in (("a", R1, "A: handbrake (R1)"), ("rb", CIRCLE, "RB: shoot (Circle)"),
                                 ("x", L2, "X: look left (L2)"), ("b", R2, "B: look right (R2)"),
                                 ("lb", L1, "LB: radio (L1)"), ("y", 0, "")):
            if not want:
                continue
            self.gp(name, 1)
            p = self.pad()
            self.gp(name, 0)
            self.ok(what, p["buttons"] == want, "buttons %04x" % p["buttons"])
            time.sleep(0.3)
        self.gp("x", 1)
        self.gp("b", 1)
        p = self.pad()
        self.gp("x", 0)
        self.gp("b", 0)
        self.ok("X + B: look behind (L2 + R2)", p["buttons"] == L2 | R2, "buttons %04x" % p["buttons"])

        # a trigger held from one context into another is dead there until let go: RT firing on foot, then warped into
        # a car, does not accelerate it
        S = rig.Scm
        g.scm(S.op(0x0216, S.PLAYER, S.f(575.0), S.f(175.0), S.f(-100.0)))  # WARP_CHAR_FROM_CAR_TO_COORD
        for _ in range(20):
            if self.modern().get("ctx") == "foot":
                break
            time.sleep(0.25)
        time.sleep(1.0)
        self.give(19)
        self.gp("rt", 1)
        time.sleep(0.5)
        g.spawn_car(211)
        for _ in range(40):
            if self.modern().get("ctx") == "drive":
                break
            time.sleep(0.25)
        p = self.pad()
        self.ok("RT held from the street: no gas in the car", self.modern().get("ctx") == "drive" and not p["buttons"] & CROSS and self.cpad(0x2A) == 0,
                "%s buttons %04x CPad Cross %d" % (self.modern(), p["buttons"], self.cpad(0x2A)))
        self.gp("rt", 0)
        time.sleep(0.3)
        self.gp("rt", 1)
        p = self.pad()
        self.gp("rt", 0)
        self.ok("... pulled again: it accelerates", p["buttons"] & CROSS and p.get("cross", 0) >= 63, "buttons %04x byte %d" % (p["buttons"], p.get("cross", 0)))

    # ---- getting in: RT pulled during the animation accelerates once he sits ----
    def enter(self):
        g = self.g
        S = rig.Scm
        g.scm(S.op(0x0216, S.PLAYER, S.f(575.0), S.f(175.0), S.f(-100.0)))  # out of any car
        time.sleep(1.5)
        g.teleport(575.0, 175.0, -100.0, 0.0)
        time.sleep(2.0)
        ped, (x, y, _), _ = g.player()
        fx, fy = g.peekf(ped + 0x10, 2)
        g.scm(S.op(S.REQUEST_MODEL, S.i(211)) + S.op(S.LOAD_ALL_MODELS_NOW) +
              S.op(S.CREATE_CAR, S.i(211), S.f(x + fx * 4), S.f(y + fy * 4), S.f(-100.0), S.LOCAL0))
        time.sleep(1.0)
        self.tap("y")
        ctx, t0 = None, time.time()
        while time.time() - t0 < 10:
            st = g.u32(ped + 0x8C4)
            if st == 0x3D and ctx is None:
                self.gp("rt", 1)
                ctx = self.modern().get("ctx")
            if st == 0x37:
                break
            time.sleep(0.1)
        time.sleep(0.5)
        cross = self.cpad(0x2A)
        time.sleep(1.0)
        v = self.speed() if self.vehicle() else 0.0
        self.gp("rt", 0)
        self.ok("RT pulled while getting in: accelerates once he sits", ctx == "enter" and cross == 255 and v > 0.05,
                "context while getting in %s, CPad Cross %d, speed %.3f" % (ctx, cross, v))

    def bike(self):
        g = self.g
        S = rig.Scm
        g.scm(S.op(0x0216, S.PLAYER, S.f(575.0), S.f(175.0), S.f(-100.0)))
        time.sleep(1.5)
        g.teleport(575.0, 175.0, -100.0, 0.0)
        time.sleep(2.0)
        self.give(25, 300)
        g.spawn_car(190)  # a motorbike
        time.sleep(2.5)
        _, _, _, _, ammo0 = self.weapon()
        self.gp("rb", 1)
        p = self.pad()
        time.sleep(1.0)
        self.gp("rb", 0)
        time.sleep(0.3)
        ammo1 = self.weapon()[4]
        self.ok("a bike: RB fires ahead (Circle)", self.modern().get("ctx") == "drive" and p["buttons"] & CIRCLE and ammo1 < ammo0,
                "%s buttons %04x ammo %d -> %d" % (self.modern(), p["buttons"], ammo0, ammo1))

    def air(self):
        g = self.g
        S = rig.Scm
        g.scm(S.op(0x0216, S.PLAYER, S.f(575.0), S.f(175.0), S.f(-100.0)))
        time.sleep(1.5)
        g.teleport(575.0, 175.0, -100.0, 0.0)
        time.sleep(2.0)
        g.spawn_car(173, ahead=8.0)  # a helicopter
        time.sleep(2.5)
        veh = self.vehicle()
        z0 = g.peekf(veh + 0x38, 1)[0]
        self.gp("rt", 1)
        p = self.pad()
        time.sleep(4.0)  # (the rotor spins up first)
        z1 = g.peekf(veh + 0x38, 1)[0]
        (hx, hy) = g.peekf(veh + 0x10, 2)
        self.gp("lb", 1)
        q = self.pad()
        time.sleep(1.0)
        self.gp("lb", 0)
        self.gp("rt", 0)
        (kx, ky) = g.peekf(veh + 0x10, 2)
        turn = math.remainder(math.atan2(ky, kx) - math.atan2(hy, hx), 2 * math.pi)
        self.ok("a helicopter: RT climbs, LB turns left (L2)", self.modern().get("ctx") == "air" and z1 > z0 + 2 and q["buttons"] & L2 and turn > 0.3,
                "%s buttons %04x / %04x height %.1f -> %.1f turned %.2f" % (self.modern(), p["buttons"], q["buttons"], z0, z1, turn))
        g.scm(S.op(0x0216, S.PLAYER, S.f(575.0), S.f(175.0), S.f(-100.0)))
        time.sleep(1.5)

    # ---- the button prompts: Modern's buttons ----
    def prompts(self):
        g = self.g
        self.setting("enhance.prompts", 3)  # Xbox
        time.sleep(0.5)
        want = {("foot", "R1"): "pad:xbox:lt", ("foot", "O"): "pad:xbox:rt", ("foot", "L2"): "pad:xbox:dpad_l",
                ("vehicle", "X"): "pad:xbox:rt", ("vehicle", "S"): "pad:xbox:lt", ("vehicle", "R1"): "pad:xbox:south",
                ("vehicle", "O"): "pad:xbox:rb", ("menu", "T"): "pad:xbox:east", ("map", "L1"): "pad:xbox:lt"}
        got = {k: g.cmd("prompts spec %s %s" % k) for k in want}
        bad = {k: v for k, v in got.items() if v != want[k]}
        self.ok("button prompts show Modern's buttons", not bad, "wrong: %s" % bad if bad else "%d checked" % len(want))

    # ---- the pause menu's map ----
    def map(self):
        self.tap("start")
        time.sleep(1.5)
        m = self.modern()
        self.gp("lt", 1)
        p = self.pad()
        self.gp("lt", 0)
        time.sleep(0.2)
        self.gp("rt", 1)
        q = self.pad()
        self.gp("rt", 0)
        self.ok("the map: LT / RT zoom (L1 / R1)", m.get("ctx") == "map" and p["buttons"] == L1 and q["buttons"] == R1,
                "%s LT %04x RT %04x" % (m, p["buttons"], q["buttons"]))
        self.gp("b", 1)
        p = self.pad()
        self.gp("b", 0)
        time.sleep(1.0)
        self.ok("the pause menu: B goes back (Triangle)", p["buttons"] == TRI and self.modern().get("ctx") != "map",
                "buttons %04x, then %s" % (p["buttons"], self.modern()))
        for _ in range(3):  # back out of the menu
            if self.modern().get("ctx") not in ("menu", "map"):
                break
            self.tap("b")
            time.sleep(1.0)

    # ---- cheat codes: the PS2's button positions (Classic's map), Modern's buttons kept out ----
    def code(self, buttons):
        for b in buttons:
            self.tap(b)
        time.sleep(0.8)

    def cheats(self):
        g = self.g
        S = rig.Scm
        g.scm(S.op(0x0216, S.PLAYER, S.f(575.0), S.f(175.0), S.f(-100.0)))  # out of any car
        time.sleep(1.5)
        g.teleport(575.0, 175.0, -100.0, 0.0)
        time.sleep(2.0)
        ped = self.ped()
        # the armour code (up, down, left, right, square, square, L1, R1) by Classic's buttons: X is Square, LB / RB L1 / R1
        armour_code = ["up", "down", "left", "right", "x", "x", "lb", "rb"]
        g.cmd("pokef 0x%x 0" % (ped + 0x4E8))
        time.sleep(0.3)
        list0 = g.peek(PAD0 + 0xA5, 12)
        self.code(armour_code)
        armour = g.peekf(ped + 0x4E8, 1)[0]
        shadow, list1 = g.peek(SHADOW_PAD + 0xA5, 1)[0], g.peek(PAD0 + 0xA5, 12)
        self.ok("a cheat code on foot by the PS2's buttons (armour)", self.modern().get("ctx") == "foot" and armour > 0 and shadow == 0x20,
                "%s armour %.0f, the checker's copy of the pad matched: %s" % (self.modern(), armour, shadow == 0x20))
        self.ok("... Modern's buttons never reach the game's own code list", list0 == list1, "%s -> %s" % (list0.hex(), list1.hex()))

        # the health code (up, down, left, right, circle, circle, L1, R1) in a car: B is Circle; it mends the car too
        g.spawn_car(211)
        time.sleep(2.5)
        veh = self.vehicle()
        g.cmd("pokef 0x%x 400" % (veh + 0x27C))
        time.sleep(0.3)
        self.code(["up", "down", "left", "right", "b", "b", "lb", "rb"])
        vhealth = g.peekf(veh + 0x27C, 1)[0]
        self.ok("a cheat code driving by the PS2's buttons (health: the car mended)", self.modern().get("ctx") == "drive" and vhealth > 900,
                "%s car health 400 -> %.0f" % (self.modern(), vhealth))
        g.scm(S.op(0x0216, S.PLAYER, S.f(575.0), S.f(175.0), S.f(-100.0)))
        time.sleep(1.5)

        # Classic: the game's own pad and list, as before
        self.setting("pad.scheme", 0)
        time.sleep(0.5)
        g.cmd("pokef 0x%x 0" % (ped + 0x4E8))
        time.sleep(0.3)
        self.code(armour_code)
        armour = g.peekf(ped + 0x4E8, 1)[0]
        newest = g.peek(PAD0 + 0xA5, 1)[0]
        self.ok("Classic: the code through the game's own pad", armour > 0 and newest == 0x20, "armour %.0f, its list matched: %s" % (armour, newest == 0x20))
        self.setting("pad.scheme", 1)

    def run(self):
        g = self.g = rig.Game.start(save=rig.default_save(), name="modern_check", port=self.port,
                                    data_dir=os.path.join(ROOT, "build", "modern", "data"),
                                    env={"VCS_FPS": "30"})
        try:
            g.wait_ingame()
            self.ok("start from the defaults", self.setting("advanced.reset_all") == "pressed")
            self.setting("pad.scheme", 1)
            g.prime()
            g.teleport(575.0, 175.0, -100.0, 0.0)
            g.invincible(True)
            time.sleep(2.0)
            log = open(g.log_path, errors="replace").read()
            self.ok("the game asked for button pressures", "[pad] the game entered pressure mode" in log)
            g.cmd("gamepad on")
            for part in (self.foot, self.scope, self.drive, self.enter, self.bike, self.air, self.prompts, self.map, self.cheats):
                try:
                    part()
                except Exception as e:  # one part failing still runs the others
                    self.ok(part.__name__, False, "error: %s" % e)
                for name in ("a", "b", "x", "y", "lb", "rb", "start", "right", "lt", "rt", "rx", "ry", "lx", "ly", "l4",
                             "gyro_yaw"):
                    g.cmd("gamepad %s 0" % name)
                time.sleep(0.5)
            g.cmd("gamepad off")
        finally:
            g.quit()
        failed = [r for r in self.results if not r[1]]
        print("modern_check: %d/%d ok" % (len(self.results) - len(failed), len(self.results)))
        return not failed


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("out", nargs="?")
    ap.add_argument("--port", type=int, default=47674)
    a = ap.parse_args()
    out = os.path.abspath(a.out or os.path.join(ROOT, "build", "modern", time.strftime("%Y%m%d-%H%M%S")))
    os.makedirs(out, exist_ok=True)
    sys.exit(0 if Check(out, a.port).run() else 1)


if __name__ == "__main__":
    main()

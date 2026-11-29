#pragma once
// Aim Silent — ported from hook.h's UpdateSilentAimFast().
//
// What it does, in hook.h's own terms: read the local player's aiming-info
// object, take the shot's origin out of it, work out the delta from that
// origin to the target's head, and arm a hardware WRITE watchpoint on the
// direction field inside that same object so the game's own store lands
// with our delta instead of its own. The aim never moves; only the stored
// direction does, and it is the game itself that writes it.
//
// Field mapping from hook.h to this project's verified MAX INDIA offsets:
//   hook.h PlayerOffsets::HitObjInfo()   -> Offsets::aimInfo  (0xE58)
//   hook.h PlayerOffsets::AmmoBase()     -> Offsets::startPos (0x4C)
//   hook.h PlayerOffsets::SilentAimDir() -> Offsets::raycast  (0x40)
//   hook.h BoneOffsets::Head()           -> Offsets::Head     (0x6A8)
//
// aimInfo and startPos are already proven in this project: hwbp_aim's
// local_origin() reads the firing-ray origin through exactly that pair.
// raycast (0x40) is the direction field of the same struct -- it sits
// immediately before startPos (0x40 + sizeof(Vector3) == 0x4C), it is in
// the profile's "Aim & SilentAim" block marked "current working MAX
// INDIA", and it is the only field there no code had used yet. hook.h's
// SilentAimDir is server-driven (ix_rt().P.SilentAimDir, default 0), so
// there is no number to copy from it -- this identification comes from
// this project's own verified profile, not from a guess at hook.h's value.
//
// The 0.04f skull lift is hook.h's literal constant for head shots.
// The direction is the raw delta, NOT normalized -- also hook.h's.
//
// Breakpoint-only, no fallback: if the watchpoint will not arm, the frame
// is skipped and the direction field is left exactly as the game wrote
// it. A direct store here is the one visible out-of-band write the
// watchpoint exists to avoid, so it is not present as a safety net.
#include "../other/memory.hpp"
#include "../game/Offsets.h"
#include "../game/data.hpp"
#include "../game/math.hpp"
#include "hwbp_aim.hpp"
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>

namespace aim_silent {

struct Settings {
    bool enabled = false;
};

struct Status {
    bool armed = false;
    std::string text = "OFF";
};

class Controller {
public:
    static Controller& instance() { static Controller c; return c; }

    void configure(const Settings& settings) {
        std::lock_guard<std::mutex> lock(mutex_);
        settings_ = settings;
    }
    Settings settings() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return settings_;
    }
    Status status() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return status_;
    }

private:
    // Self-starting singleton, same shape as misc::Controller: the worker
    // runs from construction and idles cheaply while the toggle is off, so
    // nothing has to be wired into main().
    Controller() { worker_ = std::thread([this] { loop(); }); }
    ~Controller() { running_.store(false); if (worker_.joinable()) worker_.join(); }

    void set_status(bool armed, const char* text) {
        std::lock_guard<std::mutex> lock(mutex_);
        status_.armed = armed;
        status_.text = text;
    }

    static bool finite3(const Vector3& v) {
        return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
    }

    void release(const char* text) {
        if (armed_) {
            if (driver) driver->silent_bp_disarm();
            armed_ = false;
        }
        set_status(false, text);
    }

    // Same selection the aim engine uses -- same player snapshot, same
    // view matrix, same FOV radius and range from its own settings, same
    // eligibility filters, and the same head-collider-then-head-bone
    // preference. Aim Silent and the aim features therefore never
    // disagree about which enemy is the target.
    bool select_target(Vector3& headWorld, const char*& why) const {
        const auto aim = hwbp_aim::controller().settings();
        std::lock_guard<std::mutex> lock(data::players_mutex);
        const data::TouchFrame frame = data::touchFrame;
        float best_radius = aim.fov;
        bool found = false;
        for (const auto& player : data::players) {
            if (!player.addr || player.curHP <= 0 || !player.isVisible ||
                player.isKnocked || player.distance > aim.range) continue;
            const Vector3 head = (finite3(player.headColliderWorld) &&
                                  player.headColliderWorld != Vector3::Zero())
                                 ? player.headColliderWorld : player.headWorld;
            if (!finite3(head) || head == Vector3::Zero()) continue;
            const Vector3 screen = WorldToScreenPoint(frame.view, head);
            if (!finite3(screen) || screen.x < 1 || screen.y < 1 ||
                screen.x >= g_sw || screen.y >= g_sh) continue;
            const float radius = std::hypot(screen.x - g_sw * 0.5f, screen.y - g_sh * 0.5f);
            if (radius >= best_radius) continue;
            best_radius = radius;
            headWorld = head;
            found = true;
        }
        if (!found) why = "Waiting for target in FOV";
        return found;
    }

    void loop() {
        while (running_.load()) {
            const Settings settings = this->settings();

            if (!settings.enabled || !driver || !data::inMatch.load()) {
                release(settings.enabled ? "Waiting for match" : "OFF");
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
                continue;
            }
            if (!driver->silent_bp_supported()) {
                release("Unsupported on this driver");
                std::this_thread::sleep_for(std::chrono::milliseconds(250));
                continue;
            }

            const uint64_t local = data::localPlayerAddr.load();
            if (!local || local <= 0x10000ULL) {
                release("Waiting for local player");
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
                continue;
            }

            // aimInfo is the object both the origin and the direction live
            // in; it is replaced as the player's aim state changes, which is
            // why the watched address is re-resolved every poll rather than
            // cached.
            const uint64_t aimInfo = rpm<uint64_t>(local + Offsets::aimInfo);
            if (!aimInfo || aimInfo <= 0x10000ULL) {
                set_status(armed_, "Waiting for aim info");
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                continue;
            }

            Vector3 headWorld = Vector3::Zero();
            const char* why = "No target in FOV";
            if (!select_target(headWorld, why)) {
                release(why);
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                continue;
            }

            const Vector3 origin = rpm<Vector3>(aimInfo + Offsets::startPos);
            if (!finite3(origin) || origin == Vector3::Zero()) {
                set_status(armed_, "Waiting for shot origin");
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                continue;
            }

            // hook.h's literal skull lift for head shots.
            Vector3 target = headWorld;
            target.y += 0.04f;

            // Raw delta, not normalized -- hook.h writes it exactly so.
            const float dir[3] = {
                target.x - origin.x,
                target.y - origin.y,
                target.z - origin.z
            };
            if (!std::isfinite(dir[0]) || !std::isfinite(dir[1]) || !std::isfinite(dir[2])) {
                set_status(armed_, "Invalid direction");
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                continue;
            }

            const uintptr_t dirAddr = static_cast<uintptr_t>(aimInfo) + Offsets::raycast;
            if (driver->silent_bp_arm(dirAddr, dir)) {
                armed_ = true;
                set_status(true, driver->silent_bp_stage());
            } else {
                // No fallback write. The arm failed, so this frame is skipped
                // and the game's own direction stands.
                armed_ = driver->silent_bp_armed();
                set_status(armed_, driver->silent_bp_stage());
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        release("OFF");
    }

    mutable std::mutex mutex_;
    Settings settings_{};
    Status status_{};
    std::atomic<bool> running_{true};
    bool armed_ = false;
    std::thread worker_;
};

inline Controller& controller() { return Controller::instance(); }

} // namespace aim_silent

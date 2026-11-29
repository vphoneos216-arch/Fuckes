#pragma once
// Server-side offsets -> Offsets::
//
// hardware_bt already parsed the server's offset JSON: Login.h calls
// ix_rt_apply_json(sec) on the decrypted licence secret, which fills
// ix_rt().P and ix_rt().B. Nothing ever read them back out, so the game
// code kept using the static MAX INDIA numbers in Offsets.h and every
// server-driven field -- SilentAimDir among them -- stayed unused.
//
// This is that missing bridge. It is deliberately additive: a server
// value is applied ONLY when it is non-zero, so anything the panel does
// not send keeps the static profile value it already had. Nothing is
// overwritten with a zero and nothing is invented here -- every number
// comes either from the server or from the existing verified profile.
//
// Order matters and is handled in main(): versions::Apply() loads the
// static profile first, then this runs, so server values win and the
// profile fills the gaps.
//
// Only unambiguous name pairs are mapped. Where INX's key and this
// project's field do not clearly describe the same thing, the field is
// left on its static value rather than guessed at -- that guessing is
// exactly what produced the HedColider mistake, where a pointer field
// was treated as a bone transform.
#include "../../includes/ix_features.h"
#include "../../includes/ix_rt_offsets.h"
#include "Offsets.h"
#include <cstdio>

namespace server_offsets {

struct Report {
    unsigned applied = 0;   // fields taken from the server
    unsigned skipped = 0;   // fields the server left at zero
    bool silent_aim_dir = false;  // did the server supply SilentAimDir?
};

// Applies one field, counting whether the server actually supplied it.
inline void take(uintptr_t& destination, uintptr_t value, Report& report) {
    if (value) { destination = value; ++report.applied; }
    else       { ++report.skipped; }
}

inline Report apply() {
    Report report{};
    const auto& P = ix_rt().P;
    const auto& B = ix_rt().B;

    // ---- Core chain ----
    take(Offsets::GameFacade,           P.GameFacade,   report);
    if (P.GameFacade) Offsets::GameFacade_TypeInfo = P.GameFacade;
    take(Offsets::MatchIsRunning,       P.MatchRunning, report);
    take(Offsets::localPlayer,          P.MatchLocal,   report);
    if (P.MatchLocal) Offsets::LocalPlayer = P.MatchLocal;
    take(Offsets::Dictionary,           P.Dictionary,   report);
    if (P.Dictionary) Offsets::DictionaryEntities = P.Dictionary;

    // ---- Player ----
    take(Offsets::Player_IsDead,        P.IsDead,       report);
    if (P.IsDead) Offsets::Player_isdead = P.IsDead;
    take(Offsets::Health,               P.Health,       report);
    take(Offsets::NamePtr,              P.NickName,     report);
    if (P.NickName) Offsets::Player_Name = P.NickName;
    take(Offsets::IsClientBot,          P.IsClientBot,  report);
    if (P.IsClientBot) Offsets::IsBot = P.IsClientBot;

    // ---- Visibility / avatar ----
    take(Offsets::AvatarManager,        P.AvatarManager, report);
    take(Offsets::UmaAvatarSimple,      P.AvatarSimple,  report);
    if (P.AvatarSimple) Offsets::Avatar = P.AvatarSimple;
    take(Offsets::IsVisible,            P.IsVisible,     report);
    if (P.IsVisible) Offsets::Avatar_IsVisible = P.IsVisible;
    take(Offsets::UmaData,              P.UmaData,       report);
    if (P.UmaData) Offsets::Avatar_Data = P.UmaData;

    // ---- Camera / view ----
    take(Offsets::FollowCamera,         P.FollowCamera,  report);
    take(Offsets::Matrix,               P.ViewMatrix,    report);

    // ---- Aim & silent aim ----
    // HitObjInfo/AmmoBase are the pair hwbp_aim's local_origin() already
    // proved out as aimInfo/startPos, so these are a known-good match.
    take(Offsets::AimRotation,          P.Rotation,      report);
    take(Offsets::isFiring,             P.IsFiring,      report);
    if (P.IsFiring) Offsets::sAim1 = P.IsFiring;
    take(Offsets::aimInfo,              P.HitObjInfo,    report);
    if (P.HitObjInfo) Offsets::sAim2 = P.HitObjInfo;
    take(Offsets::startPos,             P.AmmoBase,      report);
    if (P.AmmoBase) Offsets::sAim3 = P.AmmoBase;
    // The one that matters most for Aim Silent: until now this was
    // inferred from the profile's raycast field. A server value replaces
    // that inference with the real thing.
    take(Offsets::SilentAimDir,         P.SilentAimDir,  report);
    report.silent_aim_dir = P.SilentAimDir != 0;

    // ---- Weapon / inventory ----
    take(Offsets::InventoryManager,     P.InventoryManager,    report);
    take(Offsets::Item,                 P.InventoryActiveItem, report);
    take(Offsets::WeaponComponent,      P.InventoryWeaponComp, report);
    take(Offsets::NoRecoil,             P.InventoryNoRecoil,   report);
    take(Offsets::PlayerAttributes,     P.PlayerAttributes,    report);
    take(Offsets::ShootNoReload,        P.ShootNoReload,       report);
    take(Offsets::GhostHack,            P.GhostHack,           report);

    // ---- Transform chain ----
    take(Offsets::transformValue,       P.TfObject,        report);
    if (P.TfObject) Offsets::transformObjValue = P.TfObject;
    take(Offsets::indexValue,           P.TfIndex,         report);
    take(Offsets::matrixValue,          P.TfMatrix,        report);
    take(Offsets::matrixListValue,      P.TfMatrixList,    report);
    take(Offsets::matrixIndicesValue,   P.TfMatrixIndices, report);
    take(Offsets::resultValue,          P.TfStride,        report);
    if (P.TfStride) Offsets::tMatrixValue = P.TfStride;

    // ---- Bones ----
    take(Offsets::Head,                 B.Head,          report);
    take(Offsets::Hip,                  B.Hip,           report);
    take(Offsets::Spine,                B.Chest,         report);
    take(Offsets::Root,                 B.Root,          report);
    take(Offsets::lShoulder,            B.LeftShoulder,  report);
    take(Offsets::rShoulder,            B.RightShoulder, report);
    take(Offsets::lAnkle,               B.LeftAnkle,     report);
    take(Offsets::rAnkle,               B.RightAnkle,    report);
    take(Offsets::lToe,                 B.LeftToe,       report);
    take(Offsets::rToe,                 B.RightToe,      report);
    take(Offsets::lElbow,               B.LeftForearm,   report);
    take(Offsets::rElbow,               B.RightForearm,  report);
    take(Offsets::lHand,                B.LeftHand,      report);
    take(Offsets::rHand,                B.RightHand,     report);

    // Feet is an alias of Root and is copied at definition time, so it has
    // to follow a server-supplied Root rather than keep the static one.
    if (B.Root) Offsets::Feet = B.Root;

    return report;
}

// Called from main() after the static profile is applied.
inline void apply_and_report() {
    if (!ix_rt().ready.load(std::memory_order_acquire)) {
        std::puts("Offsets: server set not available; using the built-in MAX INDIA profile");
        return;
    }
    const Report report = apply();
    std::printf("Offsets: %u from server, %u kept from the built-in profile\n",
                report.applied, report.skipped);
    std::printf("Aim Silent direction field: %s\n",
                report.silent_aim_dir
                    ? "from server (SilentAimDir)"
                    : "server sent none; using the profile's raycast field");
    // Make the licence gate visible at startup rather than only as a
    // locked tab, so a denied feature is obvious before the menu opens.
    if (!ix_feat_has_block())
        std::puts("Licence features: no features block in the secret; nothing locked");
    else
        std::printf("Licence features: aim=%s esp=%s exploit=%s\n",
                    ix_feat_aim() ? "on" : "LOCKED",
                    ix_feat_esp() ? "on" : "LOCKED",
                    ix_feat_exploit() ? "on" : "LOCKED");
}

} // namespace server_offsets

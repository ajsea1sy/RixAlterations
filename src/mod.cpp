// Standard library headers must be parsed before the game headers. Aurora's
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

#include "mods/service.hpp"
#include "mods/svc/config.h"
#include "mods/svc/file.h"
#include "mods/svc/hook.hpp"
#include "mods/svc/log.hpp"
#include "mods/svc/overlay.h"
#include "mods/svc/save.h"
#include "mods/svc/ui.h"

#include "SSystem/SComponent/c_math.h"

#include "d/actor/d_a_alink.h"
#include "d/actor/d_a_arrow.h"
#include "d/actor/d_a_crod.h"
#include "d/actor/d_a_midna.h"
#include "d/actor/d_a_nbomb.h"
#include "d/actor/d_a_npc_taro.h"
#include "d/actor/d_a_player.h"
#include "d/actor/d_a_spinner.h"
#include "d/d_bg_w_base.h"
#include "d/d_bomb.h"
#include "d/d_cc_uty.h"
#include "d/d_com_inf_game.h"
#include "d/d_menu_fmap.h"
#include "d/d_save.h"
#include "d/d_camera.h"
#include "f_op/f_op_actor_mng.h"
#include "f_pc/f_pc_name.h"
#include "m_Do/m_Do_controller_pad.h"

DEFINE_MOD();

IMPORT_SERVICE(LogService, svc_log);
IMPORT_SERVICE(HookService, svc_hook);
IMPORT_SERVICE(ConfigService, svc_config);
IMPORT_SERVICE(UiService, svc_ui);
IMPORT_OPTIONAL_SERVICE(SaveService, svc_save);
IMPORT_OPTIONAL_SERVICE(FileService, svc_file);
IMPORT_OPTIONAL_SERVICE(OverlayService, svc_overlay);

// Hook targets
DEFINE_HOOK_SYMBOL("daAlink_c::checkSwordDraw", bool(daAlink_c*), WolfSwordDraw);
DEFINE_HOOK_SYMBOL("daAlink_c::checkShieldDraw", bool(daAlink_c*), WolfShieldDraw);
DEFINE_HOOK(&dSv_player_status_b_c::onTransformLV, OnTransformLV);
DEFINE_HOOK(&dSv_player_status_b_c::offTransformLV, OffTransformLV);
DEFINE_HOOK(&dSv_info_c::memory_to_card, SaveToCard);
DEFINE_HOOK(&daAlink_c::modelDraw, LinkModelDraw);
DEFINE_HOOK(&daCrod_c::draw, CrodDraw);
DEFINE_HOOK(&daSpinner_c::draw, SpinnerDraw);
DEFINE_HOOK(&daArrow_c::draw, ArrowDraw);
DEFINE_HOOK(&dCamera_c::updatePad, CameraUpdatePad);
DEFINE_HOOK(&daAlink_c::setBodyAngleToCamera, LinkCameraLook);
DEFINE_HOOK(&daAlink_c::procCoSubjectivity, LinkSubjectivity);
DEFINE_HOOK_SYMBOL("dComIfGs_setMemoryToCard", void(u8*, int), SaveMemoryToCard);
DEFINE_HOOK_SYMBOL("dComIfGp_setStartStage", void(dStage_startStage_c*), StartStage);
DEFINE_HOOK(&at_power_check, AtPowerCheck);
DEFINE_HOOK(&cc_at_check, CcAtCheck);
DEFINE_HOOK(&daAlink_c::setCollision, LinkSetCollision);
DEFINE_HOOK(&daAlink_c::checkNewItemChange, CheckNewItemChange);
DEFINE_HOOK(&daAlink_c::setItemActor, SetItemActor);
DEFINE_HOOK(&daMidna_c::draw, MidnaDraw);
DEFINE_HOOK(&dMenu_Fmap_c::_create, FieldMapCreate);
DEFINE_HOOK(&dMenu_Fmap_c::all_map_init, FieldMapAllInit);
DEFINE_HOOK(&daAlink_c::setIceSlipSpeed, LinkIceSlip);
DEFINE_HOOK(&daNpc_Taro_c::wait, TaroWait);
DEFINE_HOOK(&daAlink_c::checkDamageAction, LinkDamageAction);
DEFINE_HOOK(&daAlink_c::setArrowShieldActor, LinkArrowShield);
DEFINE_HOOK(&daArrow_c::procMove, ArrowMove);

namespace {
constexpr int kTransformLevel = 3;
constexpr u32 SUBJECTIVITY_CAMERA_MODE = 4;
constexpr u32 MAX_PAD_ID = 4;
constexpr u16 STICK_ANGLE_OFFSET = 0x8000u;
constexpr char kLocationBlobName[] = "save-location";
constexpr uint32_t kLocationMagic = 0x4C4F4352;
constexpr uint16_t kLocationVersion = 1;
constexpr size_t kStageNameCapacity = 16;
constexpr uint32_t kSaveSlotCount = 3;
constexpr u16 kMaxSafeAttackPower = 0x7FFF;
constexpr size_t kDamageContextDepth = 8;

enum DamageMode {
    DAMAGE_OFF = 0,
    DAMAGE_ALL_ATTACKS = 1,
    DAMAGE_EXPLOSIONS = 2,
};

enum WolfWeaponsMode {
    WOLF_WEAPONS_OFF = 0,
    WOLF_WEAPONS_LEGACY = 1,
    WOLF_WEAPONS_SAFE = 2,
};

enum ExplosivesTweaksMode {
    EXPLOSIVES_OFF = 0,
    EXPLOSIVES_NO_BOMB_LIMIT = 1,
    EXPLOSIVES_BOMBS_GALORE = 2,
};

constexpr int kBombsGaloreDefault = 5;
constexpr int kBombsGaloreMin = 1;
constexpr int kBombsGaloreMax = 12;
constexpr f32 kBombsGaloreRadius = 60.0f;
constexpr f32 kBombsGaloreHeight = 10.0f;

constexpr const char* kWolfWeaponsDescription =
    "Forces Wolf form to have weapons on the model's back just like the Ordon as Wolf segment. "
    "Legacy also forces Transform Level 3 (Midna is not on back.) Charge attack will be unavailable. Neither will opening doors as Wolf nor tackling Ganon. "
    "Safe shows the same weapons but leaves the save untouched and simply hides Midna instead.";
constexpr const char* kExplosivesTweaksDescription =
    "No Bomb Limit removes the game's limits of 3 active bombs and 2 active bomblings. "
    "Bombs Galore does the same as well as spawning extra bombs around Link whenever he pulls one out. The extra bombs match the type Link pulled out.";
constexpr const char* kBombsGaloreCountDescription =
    "How many extra bombs Bombs Galore spawns around Link. Only used while Mode is Bombs Galore.";
constexpr const char* kAlwaysPortalsDescription =
    "Show the warp portals as soon as the map opens, without talking to Midna or pressing the Portals keybind. "
    "The Portals keybind still hides them for the current map screen, and they are shown again the next time the map is opened.";
constexpr const char* kSlipperyDescription =
    "Treats every surface Link stands on as ice, so he slips and slides the same way he does on ice.";
constexpr const char* kWolfAnywhereDescription =
    "Talo never notices Wolf Link, so the cutscene never plays and every NPC stays in Kakariko Village.";
constexpr const char* kUnburnableShieldsDescription =
    "The Ordon Shield and Wooden Shield no longer catch fire from fiery enemy attacks or burning arrows.";
constexpr const char* kNoFalloffDescription =
    "Arrows fired from the Hero's Bow and pellets fired from the Slingshot fly in a straight line instead of dropping after a while.";
constexpr f32 kNoFalloffFlyMax = 1000000.0f;
static const char* const kBasicOptions[] = {"False", "True"};
static const char* const kOnOffOptions[] = {"Off", "On"};
static const char* const kWolfWeaponsOptions[] = {"Off", "Legacy", "Safe"};
static const char* const kExplosivesTweaksOptions[] = {"Off", "No Bomb Limit", "Bombs Galore"};
static const char* const kDamageOptions[] = {"Off", "All Attacks", "Explosions"};
static const char* const kDominionRodOptions[] = {"False", "True", "True (Rod Only)", "True (Energy-Ball Only)"};
static const char* const kBowOptions[] = {"False", "True", "True (Bow Only)", "True (Arrows Only)"};

enum HideMode { HIDE_OFF = 0, HIDE_ALL = 1, HIDE_PART_A = 2, HIDE_PART_B = 3 };
struct InvisibleItem {
    const char* name;
    const char* label;
    const char* help;
    const char* const* options;
    size_t option_count;
    ConfigVarHandle handle;
    int mode;
};
enum InvisibleIndex {
    INVIS_SWORD, INVIS_SHIELD, INVIS_DOMINION, INVIS_BOW, INVIS_BALL_CHAIN,
    INVIS_CLAWSHOT, INVIS_HORSE_CALL, INVIS_SPINNER, INVIS_SLINGSHOT,
    INVIS_BOTTLES, INVIS_IRON_BOOTS, INVIS_COUNT
};
InvisibleItem g_invisible[INVIS_COUNT] = {
    {"invisibleSword", "Sword", "Hides any sword and its sheath. But not in the Equipment screen. Light Sword particles still render.", kBasicOptions, 2, 0, HIDE_OFF},
    {"invisibleShield", "Shield", "Hides any shield. But not in the Equipment screen.", kBasicOptions, 2, 0, HIDE_OFF},
    {"invisibleDominionRod", "Dominion Rod", "Hides the Dominion Rod (unpowered and powered). True (Rod Only) hides just the rod, True (Energy-Ball Only) hides just the energy ball it throws.", kDominionRodOptions, 4, 0, HIDE_OFF},
    {"invisibleBow", "Hero's Bow", "Hides the Hero's Bow.", kBowOptions, 4, 0, HIDE_OFF},
    {"invisibleBallAndChain", "Ball and Chain", "Hides the Ball and Chain. The chain itself is still drawn.", kBasicOptions, 2, 0, HIDE_OFF},
    {"invisibleClawshot", "Clawshot(s)", "Hides the Clawshot and the Double Clawshots. The chain itself is still drawn.", kBasicOptions, 2, 0, HIDE_OFF},
    {"invisibleHorseCall", "Horse Call", "Hides the Horse Call.", kBasicOptions, 2, 0, HIDE_OFF},
    {"invisibleSpinner", "Spinner", "Hides the Spinner.", kBasicOptions, 2, 0, HIDE_OFF},
    {"invisibleSlingshot", "Slingshot", "Hides the Slingshot.", kBasicOptions, 2, 0, HIDE_OFF},
    {"invisibleBottles", "Bottles", "Hides bottles and its contents.", kBasicOptions, 2, 0, HIDE_OFF},
    {"invisibleIronBoots", "Iron Boots", "Hides the Iron Boots.", kBasicOptions, 2, 0, HIDE_OFF},
};

struct LocationRecord {
    uint32_t magic;
    uint16_t version;
    uint16_t size;
    char stage[kStageNameCapacity];
    float position[3];
    int16_t angleY;
    int8_t room;
    int8_t layer;
};
static_assert(sizeof(LocationRecord) == 40);
struct PendingSave { LocationRecord location{}; uint32_t slot = 0; bool valid = false; };
struct LoadedLocation { LocationRecord location{}; bool valid = false; };

UiWindowHandle g_configWindow = 0;
ConfigVarHandle g_cvarWolfWeapons = 0;
ConfigVarHandle g_cvarDynamicFpv = 0;
ConfigVarHandle g_cvarRememberLocation = 0;
ConfigVarHandle g_cvarHydrogenBomb = 0;
ConfigVarHandle g_cvarLogging = 0;
ConfigVarHandle g_cvarNoHurtbox = 0;
ConfigVarHandle g_cvarExplosivesTweaks = 0;
ConfigVarHandle g_cvarBombsGaloreCount = 0;
ConfigVarHandle g_cvarAlwaysPortals = 0;
ConfigVarHandle g_cvarSlippery = 0;
ConfigVarHandle g_cvarWolfAnywhere = 0;
ConfigVarHandle g_cvarUnburnableShields = 0;
ConfigVarHandle g_cvarNoFalloff = 0;
ConfigVarHandle g_cvarAssetReplacements = 0;
ConfigVarHandle g_cvarAssetSourcePath = 0;
ConfigVarHandle g_cvarAssetTargetFile = 0;
ConfigVarHandle g_cvarAssetName = 0;
SaveObserverHandle g_locationSaveObserver = 0;
int g_wolfWeaponsMode = WOLF_WEAPONS_OFF;
bool g_dynamicFpv = false;
bool g_rememberLocation = false;
bool g_logging = true;

void log_info(const char* message) { if (g_logging) mods::log::info("{}", message); }
void log_warn(const char* message) { if (g_logging) mods::log::warn("{}", message); }
bool g_noHurtbox = false;
int g_hydrogenBombMode = DAMAGE_OFF;
int g_explosivesTweaksMode = EXPLOSIVES_OFF;
int g_bombsGaloreCount = kBombsGaloreDefault;
bool g_alwaysPortals = false;
bool g_forcePortals = false;
bool g_slippery = false;
bool g_wolfAnywhere = false;
bool g_unburnableShields = false;
bool g_noFalloff = false;
u8 g_savedGndPolyCode = 0;
bool g_savedGndPolyCodeValid = false;
bool g_forcing = false;
bool g_originalLv3 = false;
bool g_selfWrite = false;
bool g_savePatched = false;
uint32_t g_activeSlot = 0;
bool g_hasActiveSlot = false;
PendingSave g_pendingLocationSave;
LoadedLocation g_loadedLocation;
fopAc_ac_c* g_damageTargets[kDamageContextDepth]{};
size_t g_damageContextDepth = 0;

struct StickState { f32 x; f32 y; f32 value; s16 angle; };
struct CameraInputState { interface_of_controller_pad* pad = nullptr; StickState subStick{}; };
CameraInputState s_cameraInput;
struct LinkLookInput { daAlink_c* link = nullptr; f32 moveValue = 0.0f; s16 stickAngle = 0; };
LinkLookInput s_linkLookInput;

inline StickState cstick_read(const interface_of_controller_pad& pad) {
    return {pad.mCStickPosX, pad.mCStickPosY, pad.mCStickValue, pad.mCStickAngle};
}
inline void cstick_write(interface_of_controller_pad& pad, const StickState& stick) {
    pad.mCStickPosX = stick.x; pad.mCStickPosY = stick.y;
    pad.mCStickValue = stick.value; pad.mCStickAngle = stick.angle;
}

bool is_player_bomb(const fopAc_ac_c* actor) {
    if (actor == nullptr || fopAcM_GetName(const_cast<fopAc_ac_c*>(actor)) != fpcNm_NBOMB_e) return false;
    const auto* bomb = static_cast<const daNbomb_c*>(actor);
    return bomb->mType == daNbomb_c::TYPE_NORMAL_PLAYER ||
           bomb->mType == daNbomb_c::TYPE_WATER_PLAYER ||
           bomb->mType == daNbomb_c::TYPE_INSECT_PLAYER;
}

struct BombCounters { u8 active = 0; u8 bomblings = 0; bool saved = false; };
struct BombPull { fopAc_ac_c* held = nullptr; int item = dItemNo_NONE_e; bool active = false; };
BombCounters s_bombCounters;
BombPull s_bombPull;

HookAction check_new_item_change_pre(ModContext*, void* args, void*, void*) {
    if (s_bombCounters.saved || g_explosivesTweaksMode == EXPLOSIVES_OFF) return HOOK_CONTINUE;
    auto* link = mods::arg<daAlink_c*>(args, 0);
    if (!link) return HOOK_CONTINUE;
    s_bombCounters.active = link->mActiveBombNum;
    s_bombCounters.bomblings = link->field_0x2fcf;
    s_bombCounters.saved = true;
    link->mActiveBombNum = 0;
    link->field_0x2fcf = 0;
    return HOOK_CONTINUE;
}

void check_new_item_change_post(ModContext*, void* args, void*, void*) {
    if (!s_bombCounters.saved) return;
    s_bombCounters.saved = false;
    auto* link = mods::arg<daAlink_c*>(args, 0);
    if (!link) return;
    link->mActiveBombNum = s_bombCounters.active;
    link->field_0x2fcf = s_bombCounters.bomblings;
}

void spawn_extra_bombs(daAlink_c* link, int bombItem) {
    const int count = g_bombsGaloreCount;
    if (count <= 0) return;
    const s16 angleStep = static_cast<s16>(0x10000 / count);
    const cXyz center = link->current.pos;
    for (int i = 0; i < count; ++i) {
        const s16 angle = static_cast<s16>(angleStep * i);
        cXyz position = center;
        position.x += cM_ssin(angle) * kBombsGaloreRadius;
        position.z += cM_scos(angle) * kBombsGaloreRadius;
        position.y += kBombsGaloreHeight;
        if (bombItem == dItemNo_WATER_BOMB_e) {
            dBomb_c::createWaterBombPlayer(&position);
        } else {
            dBomb_c::createNormalBombPlayer(&position);
        }
    }
}


HookAction set_item_actor_pre(ModContext*, void* args, void*, void*) {
    s_bombPull = {};
    if (g_explosivesTweaksMode != EXPLOSIVES_BOMBS_GALORE) return HOOK_CONTINUE;
    auto* link = mods::arg<daAlink_c*>(args, 0);
    if (!link || !link->checkReadyItem()) return HOOK_CONTINUE;
    const int item = link->mEquipItem;
    if (item != dItemNo_NORMAL_BOMB_e && item != dItemNo_WATER_BOMB_e) return HOOK_CONTINUE;
    s_bombPull.active = true;
    s_bombPull.item = item;
    s_bombPull.held = link->mGrabItemAcKeep.getActor();
    return HOOK_CONTINUE;
}

void set_item_actor_post(ModContext*, void* args, void*, void*) {
    if (!s_bombPull.active) return;
    s_bombPull.active = false;
    auto* link = mods::arg<daAlink_c*>(args, 0);
    if (!link) return;
    fopAc_ac_c* held = link->mGrabItemAcKeep.getActor();
    if (held == nullptr || held == s_bombPull.held || !is_player_bomb(held)) return;
    spawn_extra_bombs(link, s_bombPull.item);
}


void no_hurtbox_post(ModContext*, void* args, void*, void*) {
    if (!g_noHurtbox) return;
    auto* link = mods::arg<daAlink_c*>(args, 0);
    if (!link) return;
    for (int i = 0; i < 3; ++i) {
        link->mTgCyls[i].OffTgSetBit();
        link->mTgCyls[i].ResetTgHit();
    }
}

HookAction cc_at_check_pre(ModContext*, void* args, void*, void*) {
    if (g_damageContextDepth < kDamageContextDepth) {
        g_damageTargets[g_damageContextDepth++] = mods::arg<fopAc_ac_c*>(args, 0);
    }
    return HOOK_CONTINUE;
}

void cc_at_check_post(ModContext*, void*, void*, void*) {
    if (g_damageContextDepth > 0) {
        g_damageTargets[--g_damageContextDepth] = nullptr;
    }
}

void boost_player_damage(ModContext*, void* args, void*, void*) {
    if (g_hydrogenBombMode == DAMAGE_OFF || g_damageContextDepth == 0) return;
    auto* info = mods::arg<dCcU_AtInfo*>(args, 0);
    if (info == nullptr || info->mpActor == nullptr || info->mpCollider == nullptr) return;

    fopAc_ac_c* target = g_damageTargets[g_damageContextDepth - 1];
    if (target == nullptr || fopAcM_GetName(target) == fpcNm_ALINK_e) return;

    const bool directLinkAttack = fopAcM_GetName(info->mpActor) == fpcNm_ALINK_e;
    const bool linkExplosion = is_player_bomb(info->mpActor);
    const bool shouldBoost = g_hydrogenBombMode == DAMAGE_ALL_ATTACKS
        ? (directLinkAttack || linkExplosion)
        : linkExplosion;
    if (shouldBoost) info->mAttackPower = kMaxSafeAttackPower;
}

bool valid_location(const LocationRecord& location) {
    return location.magic == kLocationMagic && location.version == kLocationVersion &&
        location.size == sizeof(LocationRecord) && location.stage[0] != '\0' &&
        std::memchr(location.stage, '\0', sizeof(location.stage)) != nullptr &&
        std::isfinite(location.position[0]) && std::isfinite(location.position[1]) &&
        std::isfinite(location.position[2]) && location.room >= 0 && location.room < 64 &&
        location.layer >= -1 && location.layer < 15;
}

bool capture_location(LocationRecord& location) {
    daPy_py_c* player = daPy_getLinkPlayerActorClass();
    const char* stage = dComIfGp_getStartStageName();
    if (!player || !stage || stage[0] == '\0') return false;
    const size_t stageLength = std::strlen(stage);
    if (stageLength >= sizeof(location.stage)) return false;
    location = {};
    location.magic = kLocationMagic;
    location.version = kLocationVersion;
    location.size = static_cast<uint16_t>(sizeof(location));
    std::memcpy(location.stage, stage, stageLength + 1);
    location.position[0] = player->current.pos.x;
    location.position[1] = player->current.pos.y;
    location.position[2] = player->current.pos.z;
    location.angleY = player->shape_angle.y;
    location.room = fopAcM_GetRoomNo(player);
    location.layer = dComIfGp_getStartStageLayer();
    return valid_location(location);
}

void reset_location_save_state(uint32_t slot) {
    g_activeSlot = slot;
    g_hasActiveSlot = true;
    g_pendingLocationSave = {};
    g_loadedLocation = {};
}
void clear_location_blob() { svc_save->delete_blob(mod_ctx, kLocationBlobName); }
void on_new_location_save(ModContext*, uint32_t slot, void*) { reset_location_save_state(slot); }
void on_location_save_loaded(ModContext*, uint32_t slot, void*) {
    reset_location_save_state(slot);
    if (!g_rememberLocation) return;
    LocationRecord location{};
    size_t size = sizeof(location);
    const ModResult result = svc_save->get_blob(mod_ctx, kLocationBlobName, &location, &size);
    if (result != MOD_OK || size != sizeof(location) || !valid_location(location)) return;
    g_loadedLocation.location = location;
    g_loadedLocation.valid = true;
}
void on_location_save_written(ModContext*, uint32_t slot, void*) {
    if (!g_rememberLocation) { g_pendingLocationSave = {}; return; }
    if (g_pendingLocationSave.valid && slot == g_pendingLocationSave.slot) {
        const ModResult result = svc_save->set_blob(mod_ctx, kLocationBlobName,
            &g_pendingLocationSave.location, sizeof(g_pendingLocationSave.location));
        if (result != MOD_OK) clear_location_blob();
    } else if (slot == g_activeSlot) clear_location_blob();
    g_pendingLocationSave = {};
}
HookAction on_memory_to_card_pre(ModContext*, void* args, void*, void*) {
    g_pendingLocationSave = {};
    if (!g_rememberLocation) return HOOK_CONTINUE;
    const int slot = mods::arg<int>(args, 1);
    if (!g_hasActiveSlot || slot < 0 || slot >= static_cast<int>(kSaveSlotCount) ||
        static_cast<uint32_t>(slot) != g_activeSlot) return HOOK_CONTINUE;
    LocationRecord location{};
    if (capture_location(location)) {
        g_pendingLocationSave.location = location;
        g_pendingLocationSave.slot = static_cast<uint32_t>(slot);
        g_pendingLocationSave.valid = true;
    }
    return HOOK_CONTINUE;
}
HookAction on_start_stage_pre(ModContext*, void* args, void*, void*) {
    if (!g_rememberLocation || !g_loadedLocation.valid) return HOOK_CONTINUE;
    dStage_startStage_c* stage = mods::arg<dStage_startStage_c*>(args, 0);
    if (stage) {
        const LocationRecord& loc = g_loadedLocation.location;
        stage->set(loc.stage, loc.room, -1, loc.layer);
    }
    return HOOK_CONTINUE;
}
void on_start_stage_post(ModContext*, void*, void*, void*) {
    if (!g_rememberLocation || !g_loadedLocation.valid) return;
    const LocationRecord& loc = g_loadedLocation.location;
    const cXyz position{loc.position[0], loc.position[1], loc.position[2]};
    dComIfGp_getStartStage()->set(loc.stage, loc.room, -1, loc.layer);
    dComIfGs_setRestartRoom(position, loc.angleY, loc.room);
    dComIfGs_setRestartRoomParam(0xFF000000u | (static_cast<uint32_t>(loc.room) & 0x3F));
    g_loadedLocation = {};
}

HookAction cstick_save(ModContext*, void* args, void*, void*) {
    auto* camera = mods::arg<dCamera_c*>(args, 0);
    s_cameraInput.pad = nullptr;
    if (!g_dynamicFpv || !camera || camera->Mode() != SUBJECTIVITY_CAMERA_MODE || camera->mPadID >= MAX_PAD_ID) return HOOK_CONTINUE;
    auto& pad = mDoCPd_c::getCpadInfo(camera->mPadID);
    s_cameraInput.pad = &pad; s_cameraInput.subStick = cstick_read(pad); cstick_write(pad, {});
    return HOOK_CONTINUE;
}
void cstick_restore(ModContext*, void*, void*, void*) {
    if (s_cameraInput.pad) { cstick_write(*s_cameraInput.pad, s_cameraInput.subStick); s_cameraInput.pad = nullptr; }
}
HookAction cstick_replace(ModContext*, void* args, void*, void*) {
    auto* link = mods::arg<daAlink_c*>(args, 0);
    s_linkLookInput.link = nullptr;
    if (!g_dynamicFpv || !link || link->mProcID != daAlink_c::PROC_SUBJECTIVITY) return HOOK_CONTINUE;
    s_linkLookInput.link = link; s_linkLookInput.moveValue = link->mMoveValue; s_linkLookInput.stickAngle = link->mStickAngle;
    link->mMoveValue = mDoCPd_c::getSubStickValue(PAD_1);
    link->mStickAngle = static_cast<s16>(static_cast<u16>(mDoCPd_c::getSubStickAngle(PAD_1)) + STICK_ANGLE_OFFSET);
    return HOOK_CONTINUE;
}
void cam_look(ModContext*, void*, void*, void*) {
    if (s_linkLookInput.link) {
        s_linkLookInput.link->mMoveValue = s_linkLookInput.moveValue;
        s_linkLookInput.link->mStickAngle = s_linkLookInput.stickAngle;
        s_linkLookInput.link = nullptr;
    }
}
void movement_speed(ModContext*, void* args, void*, void*) {
    if (!g_dynamicFpv) return;
    auto* link = mods::arg<daAlink_c*>(args, 0);
    if (!link || link->mProcID != daAlink_c::PROC_SUBJECTIVITY || link->checkEventRun() || !link->mpHIO) return;
    const f32 maxSpeed = link->checkWolf() ? link->mpHIO->mWolf.mWlMove.m.mMaxSpeed : link->mpHIO->mMove.m.mMaxSpeed;
    link->current.angle.y = link->mMoveAngle;
    link->mNormalSpeed = link->mStickValue * maxSpeed;
}

void set_transform_lv3(bool on) {
    g_selfWrite = true;
    if (on) dComIfGs_onTransformLV(kTransformLevel); else dComIfGs_offTransformLV(kTransformLevel);
    g_selfWrite = false;
}
void sync_transform_level() {
    if (g_wolfWeaponsMode == WOLF_WEAPONS_LEGACY) {
        if (!dComIfGp_getLinkPlayer()) return;
        if (!g_forcing) { g_originalLv3 = dComIfGs_isTransformLV(kTransformLevel) != 0; g_forcing = true; }
        if (dComIfGs_isTransformLV(kTransformLevel)) set_transform_lv3(false);
    } else if (g_forcing) {
        g_forcing = false;
        if (g_originalLv3 && !dComIfGs_isTransformLV(kTransformLevel)) set_transform_lv3(true);
    }
}
HookAction on_transform_lv_on_pre(ModContext*, void* args, void*, void*) {
    if (g_forcing && !g_selfWrite && mods::arg<int>(args, 1) == kTransformLevel) { g_originalLv3 = true; return HOOK_SKIP_ORIGINAL; }
    return HOOK_CONTINUE;
}
HookAction on_transform_lv_off_pre(ModContext*, void* args, void*, void*) {
    if (g_forcing && !g_selfWrite && mods::arg<int>(args, 1) == kTransformLevel) g_originalLv3 = false;
    return HOOK_CONTINUE;
}
HookAction on_save_to_card_pre(ModContext*, void*, void*, void*) {
    if (g_forcing && g_originalLv3 && !dComIfGs_isTransformLV(kTransformLevel)) { set_transform_lv3(true); g_savePatched = true; }
    return HOOK_CONTINUE;
}
void on_save_to_card_post(ModContext*, void*, void*, void*) {
    if (g_savePatched) { g_savePatched = false; set_transform_lv3(false); }
}
void on_save_replaced(ModContext*, uint32_t, void*) { g_forcing = false; g_savePatched = false; }
void keepWolfSwordVisible(ModContext*, void* args, void* retval, void*) {
    if (g_wolfWeaponsMode == WOLF_WEAPONS_OFF || !retval) return;
    auto* link = mods::arg<daAlink_c*>(args, 0);
    if (link && link->checkWolf() && link->checkSwordGet() && link->getSwordChangeWaitTimer() == 0 && !link->checkNoResetFlg2(daPy_py_c::FLG2_UNK_2080000)) *static_cast<bool*>(retval) = true;
}
void keepWolfShieldVisible(ModContext*, void* args, void* retval, void*) {
    if (g_wolfWeaponsMode == WOLF_WEAPONS_OFF || !retval) return;
    auto* link = mods::arg<daAlink_c*>(args, 0);
    if (link && link->checkWolf() && link->checkShieldGet() && link->getShieldChangeWaitTimer() == 0 && !link->checkNoResetFlg2(daPy_py_c::FLG2_UNK_4080000)) *static_cast<bool*>(retval) = true;
}

HookAction midna_draw(ModContext*, void* args, void* retval, void*) {
    if (g_wolfWeaponsMode != WOLF_WEAPONS_SAFE) return HOOK_CONTINUE;
    daPy_py_c* player = daPy_getLinkPlayerActorClass();
    if (!player || !player->checkMidnaRide()) return HOOK_CONTINUE;
    if (auto* midna = mods::arg<daMidna_c*>(args, 0)) midna->onStateFlg1(daMidna_c::FLG1_SHADOW_NO_DRAW);
    if (retval) *static_cast<int*>(retval) = 1;
    return HOOK_SKIP_ORIGINAL;
}
void restore_midna_shadow() {
    if (daMidna_c* midna = daPy_py_c::getMidnaActor()) midna->offStateFlg1(daMidna_c::FLG1_SHADOW_NO_DRAW);
}
bool model_is_hidden(daAlink_c* link, J3DModel* model) {
    if (!model) return false;
    if (model == link->mSwordModel || model == link->mSheathModel) return g_invisible[INVIS_SWORD].mode != HIDE_OFF;
    if (model == link->mShieldModel) return g_invisible[INVIS_SHIELD].mode != HIDE_OFF;
    if (model == link->mpLinkBootModels[0] || model == link->mpLinkBootModels[1]) return g_invisible[INVIS_IRON_BOOTS].mode != HIDE_OFF;
    if (model != link->mHeldItemModel && model != link->mpHookTipModel && model != link->field_0x0710 && model != link->field_0x0714) return false;
    if (daAlink_c::checkBottleItem(link->mEquipItem)) return g_invisible[INVIS_BOTTLES].mode != HIDE_OFF;
    switch (link->mEquipItem) {
    case dItemNo_COPY_ROD_e: case dItemNo_COPY_ROD_2_e: return g_invisible[INVIS_DOMINION].mode == HIDE_ALL || g_invisible[INVIS_DOMINION].mode == HIDE_PART_A;
    case dItemNo_BOW_e: return g_invisible[INVIS_BOW].mode == HIDE_ALL || g_invisible[INVIS_BOW].mode == HIDE_PART_A;
    case dItemNo_PACHINKO_e: return g_invisible[INVIS_SLINGSHOT].mode != HIDE_OFF;
    case dItemNo_IRONBALL_e: return g_invisible[INVIS_BALL_CHAIN].mode != HIDE_OFF;
    case dItemNo_HOOKSHOT_e: case dItemNo_W_HOOKSHOT_e: return g_invisible[INVIS_CLAWSHOT].mode != HIDE_OFF;
    case dItemNo_HORSE_FLUTE_e: return g_invisible[INVIS_HORSE_CALL].mode != HIDE_OFF;
    default: return false;
    }
}
HookAction hide_link_model(ModContext*, void* args, void*, void*) {
    auto* link = mods::arg<daAlink_c*>(args, 0);
    return link && model_is_hidden(link, mods::arg<J3DModel*>(args, 1)) ? HOOK_SKIP_ORIGINAL : HOOK_CONTINUE;
}
HookAction hide_crod_draw(ModContext*, void*, void* retval, void*) {
    const int mode = g_invisible[INVIS_DOMINION].mode;
    if (mode != HIDE_ALL && mode != HIDE_PART_B) return HOOK_CONTINUE;
    if (retval) *static_cast<int*>(retval) = 1;
    return HOOK_SKIP_ORIGINAL;
}
HookAction hide_spinner_draw(ModContext*, void*, void* retval, void*) {
    if (g_invisible[INVIS_SPINNER].mode == HIDE_OFF) return HOOK_CONTINUE;
    if (retval) *static_cast<int*>(retval) = 1;
    return HOOK_SKIP_ORIGINAL;
}
HookAction hide_arrow_draw(ModContext*, void* args, void* retval, void*) {
    (void)args;
    const int mode = g_invisible[INVIS_BOW].mode;
    if (mode != HIDE_ALL && mode != HIDE_PART_B) return HOOK_CONTINUE;
    if (retval) *static_cast<int*>(retval) = 1;
    return HOOK_SKIP_ORIGINAL;
}
void on_invisible_changed(ModContext*, ConfigVarHandle, const ConfigVarValue* value, const ConfigVarValue*, void* user) {
    auto* item = static_cast<InvisibleItem*>(user);
    item->mode = value ? static_cast<int>(value->int_value) : HIDE_OFF;
}

// Asset replacement: overlays a game disc file with an .arc the user keeps on their computer.

constexpr size_t kMaxAssetReplacements = 16;
constexpr size_t kAssetNameMaxLength = 64;
constexpr size_t kAssetPathMaxLength = 512;
constexpr const char* kAssetObjectFolder = "/res/Object/";
constexpr const char* kAssetSourceDescription =
    "Full path to the .arc file on your computer, for example C:\\Models\\myfile.arc.";
constexpr const char* kAssetTargetDescription =
    "The game file to replace, for example Alink.arc. A name without a folder is looked up in the "
    "object folder on the game disc; a full disc path such as /res/Object/Alink.arc also works.";
constexpr const char* kAssetNameDescription = "The name shown in the asset replacement list.";
constexpr const char* kAssetModeDescription =
    "Off restores the original file, On applies the replacement, and Delete forgets it. A change "
    "takes effect the next time the game loads the file, usually after changing areas or "
    "reloading a save.";
constexpr const char* kAssetUnavailableText =
    "Asset replacement is not available on this build of Dusklight.";
static const char* const kAssetModeOptions[] = {"Off", "On", "Delete"};

struct AssetReplacement {
    bool active = false;
    bool enabled = false;
    std::string name;
    std::string source;
    std::string target;
    OverlayHandle overlay = 0;
    UiElementHandle control = 0;
};

std::array<AssetReplacement, kMaxAssetReplacements> g_assetReplacements{};

std::string config_string_value(ConfigVarHandle handle) {
    size_t length = 0;
    if (handle == 0 || svc_config == nullptr ||
        svc_config->get_string(mod_ctx, handle, nullptr, 0, &length) != MOD_OK || length == 0)
    {
        return {};
    }
    std::vector<char> buffer(length + 1, '\0');
    if (svc_config->get_string(mod_ctx, handle, buffer.data(), buffer.size(), nullptr) != MOD_OK) {
        return {};
    }
    return std::string{buffer.data(), length};
}

std::string trim_asset_text(const std::string& value) {
    const auto is_space = [](char ch) {
        return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n';
    };
    size_t begin = 0;
    size_t end = value.size();
    while (begin < end && is_space(value[begin])) ++begin;
    while (end > begin && is_space(value[end - 1])) --end;
    return value.substr(begin, end - begin);
}

// Bare file names live in the object folder; anything with a folder is treated as a disc path.
std::string resolve_asset_disc_path(const std::string& target) {
    std::string path;
    for (const char ch : trim_asset_text(target)) {
        path += ch == '\\' ? '/' : ch;
    }
    if (path.empty()) return {};
    if (path.front() == '/') return path;
    if (path.find('/') != std::string::npos) return "/" + path;
    return kAssetObjectFolder + path;
}

std::string escape_asset_field(const std::string& value) {
    std::string escaped;
    escaped.reserve(value.size());
    for (const char ch : value) {
        switch (ch) {
        case '%': escaped += "%25"; break;
        case '\t': escaped += "%09"; break;
        case '\n': escaped += "%0A"; break;
        case '\r': escaped += "%0D"; break;
        default: escaped += ch; break;
        }
    }
    return escaped;
}

int hex_digit_value(char ch) {
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
    if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
    return -1;
}

bool unescape_asset_field(std::string_view value, std::string& out) {
    out.clear();
    out.reserve(value.size());
    for (size_t i = 0; i < value.size(); ++i) {
        if (value[i] != '%') {
            out += value[i];
            continue;
        }
        if (i + 2 >= value.size()) return false;
        const int high = hex_digit_value(value[i + 1]);
        const int low = hex_digit_value(value[i + 2]);
        if (high < 0 || low < 0) return false;
        out += static_cast<char>((high << 4) | low);
        i += 2;
    }
    return true;
}

std::vector<std::string_view> split_asset_text(std::string_view text, char separator) {
    std::vector<std::string_view> parts;
    size_t start = 0;
    while (true) {
        const size_t position = text.find(separator, start);
        if (position == std::string_view::npos) {
            parts.push_back(text.substr(start));
            return parts;
        }
        parts.push_back(text.substr(start, position - start));
        start = position + 1;
    }
}

// One entry per line, with the fields enabled, name, target and source separated by tabs and
// percent-escaped so a value can never split a field.
std::string serialize_asset_replacements() {
    std::string serialized;
    for (const AssetReplacement& asset : g_assetReplacements) {
        if (!asset.active) continue;
        if (!serialized.empty()) serialized += '\n';
        serialized += asset.enabled ? '1' : '0';
        serialized += '\t';
        serialized += escape_asset_field(asset.name);
        serialized += '\t';
        serialized += escape_asset_field(asset.target);
        serialized += '\t';
        serialized += escape_asset_field(asset.source);
    }
    return serialized;
}

void load_asset_replacements(const std::string& serialized) {
    for (AssetReplacement& asset : g_assetReplacements) asset = AssetReplacement{};
    size_t next = 0;
    for (const std::string_view line : split_asset_text(serialized, '\n')) {
        if (line.empty() || next >= g_assetReplacements.size()) continue;
        const auto fields = split_asset_text(line, '\t');
        if (fields.size() != 4) continue;
        std::string name;
        std::string target;
        std::string source;
        if (!unescape_asset_field(fields[1], name) || !unescape_asset_field(fields[2], target) ||
            !unescape_asset_field(fields[3], source))
        {
            continue;
        }
        name = trim_asset_text(name);
        target = resolve_asset_disc_path(target);
        source = trim_asset_text(source);
        if (name.empty() || target.empty() || source.empty()) continue;
        AssetReplacement& asset = g_assetReplacements[next++];
        asset.active = true;
        asset.enabled = fields[0] == "1";
        asset.name = name.substr(0, kAssetNameMaxLength);
        asset.target = target.substr(0, kAssetPathMaxLength);
        asset.source = source.substr(0, kAssetPathMaxLength);
    }
}

void save_asset_replacements() {
    if (g_cvarAssetReplacements == 0 || svc_config == nullptr) return;
    const std::string serialized = serialize_asset_replacements();
    const ModResult result =
        svc_config->set_string(mod_ctx, g_cvarAssetReplacements, serialized.c_str());
    if (result != MOD_OK && g_logging) mods::log::warn("could not save the asset replacements");
}

void remove_asset_overlay(AssetReplacement& asset) {
    const OverlayHandle handle = asset.overlay;
    asset.overlay = 0;
    if (handle == 0 || svc_overlay == nullptr) return;
    const ModResult result = svc_overlay->remove(mod_ctx, handle);
    if (result != MOD_OK && g_logging) {
        mods::log::warn("could not remove the overlay for '{}'", asset.target);
    }
}

ModResult apply_asset_overlay(AssetReplacement& asset) {
    if (asset.overlay != 0) return MOD_OK;
    if (svc_file == nullptr || svc_overlay == nullptr) return MOD_UNAVAILABLE;
    FileBuffer buffer = FILE_BUFFER_INIT;
    ModResult result = svc_file->read_all(mod_ctx, asset.source.c_str(), &buffer);
    if (result != MOD_OK) {
        if (g_logging) mods::log::warn("could not read the replacement file '{}'", asset.source);
        return result;
    }
    if (buffer.size == 0) {
        svc_file->free(mod_ctx, &buffer);
        if (g_logging) mods::log::warn("the replacement file '{}' is empty", asset.source);
        return MOD_INVALID_ARGUMENT;
    }
    OverlayHandle handle = 0;
    result = svc_overlay->add_buffer(mod_ctx, asset.target.c_str(), buffer.data, buffer.size, &handle);
    svc_file->free(mod_ctx, &buffer);
    if (result != MOD_OK) {
        if (g_logging) mods::log::warn("could not overlay '{}'", asset.target);
        return result;
    }
    asset.overlay = handle;
    return MOD_OK;
}

void push_asset_toast(const char* message, bool warning) {
    if (svc_ui == nullptr) return;
    UiToastDesc toast = UI_TOAST_DESC_INIT;
    toast.type = warning ? "warning" : nullptr;
    toast.body_rml = message;
    toast.duration_ms = 3000;
    svc_ui->push_toast(mod_ctx, &toast);
}

AssetReplacement* find_free_asset_slot() {
    for (AssetReplacement& asset : g_assetReplacements) {
        if (!asset.active) return &asset;
    }
    return nullptr;
}

void delete_asset_replacement(AssetReplacement& asset) {
    remove_asset_overlay(asset);
    const UiElementHandle control = asset.control;
    asset = AssetReplacement{};
    save_asset_replacements();
    if (control != 0 && svc_ui != nullptr) svc_ui->elem_set_visible(mod_ctx, control, false);
}

void set_asset_replacement_mode(AssetReplacement& asset, int mode) {
    if (mode == 2) {
        delete_asset_replacement(asset);
        return;
    }
    const bool enable = mode == 1;
    if (enable == asset.enabled) return;
    if (enable) {
        if (apply_asset_overlay(asset) != MOD_OK) {
            asset.enabled = false;
            push_asset_toast("The replacement file could not be applied.", true);
            return;
        }
        asset.enabled = true;
    } else {
        remove_asset_overlay(asset);
        asset.enabled = false;
    }
    save_asset_replacements();
}

void asset_mode_get(ModContext*, void* user_data, UiControlValue* out_value) {
    const auto* asset = static_cast<const AssetReplacement*>(user_data);
    out_value->int_value = asset != nullptr && asset->active && asset->enabled ? 1 : 0;
}

void asset_mode_set(ModContext*, void* user_data, const UiControlValue* value) {
    auto* asset = static_cast<AssetReplacement*>(user_data);
    if (asset == nullptr || !asset->active || value == nullptr) return;
    set_asset_replacement_mode(*asset, static_cast<int>(value->int_value));
}

void create_asset_replacement(ModContext*, void*) {
    if (svc_file == nullptr || svc_overlay == nullptr) {
        push_asset_toast(kAssetUnavailableText, true);
        return;
    }
    const std::string name = trim_asset_text(config_string_value(g_cvarAssetName));
    const std::string source = trim_asset_text(config_string_value(g_cvarAssetSourcePath));
    const std::string target = resolve_asset_disc_path(config_string_value(g_cvarAssetTargetFile));
    if (name.empty() || source.empty() || target.empty()) {
        push_asset_toast("Fill in the replacement, the file to replace, and a name first.", true);
        return;
    }
    if (name.size() > kAssetNameMaxLength || source.size() > kAssetPathMaxLength ||
        target.size() > kAssetPathMaxLength)
    {
        push_asset_toast("One of the asset replacement fields is too long.", true);
        return;
    }
    if (target.find(':') != std::string::npos) {
        push_asset_toast("Replace What File must be a game disc path or a plain file name.", true);
        return;
    }
    AssetReplacement* asset = find_free_asset_slot();
    if (asset == nullptr) {
        push_asset_toast("The asset replacement list is full.", true);
        return;
    }
    if (svc_file->check(mod_ctx, source.c_str()) != MOD_OK) {
        push_asset_toast("The replacement file could not be found.", true);
        return;
    }
    const UiElementHandle control = asset->control;
    *asset = AssetReplacement{};
    asset->active = true;
    asset->enabled = true;
    asset->name = name;
    asset->source = source;
    asset->target = target;
    asset->control = control;
    if (apply_asset_overlay(*asset) != MOD_OK) {
        *asset = AssetReplacement{};
        asset->control = control;
        push_asset_toast("The replacement file could not be applied.", true);
        return;
    }
    if (control != 0 && svc_ui != nullptr) {
        svc_ui->control_set_label(mod_ctx, control, asset->name.c_str());
        svc_ui->elem_set_visible(mod_ctx, control, true);
    }
    save_asset_replacements();
    svc_config->set_string(mod_ctx, g_cvarAssetName, "");
    svc_config->set_string(mod_ctx, g_cvarAssetSourcePath, "");
    svc_config->set_string(mod_ctx, g_cvarAssetTargetFile, "");
    push_asset_toast("Asset replacement added.", false);
}

ModResult add_asset_string_control(UiElementHandle pane, const char* label, const char* description,
    ConfigVarHandle config_var, size_t max_length) {
    UiControlDesc control = UI_CONTROL_DESC_INIT;
    control.kind = UI_CONTROL_STRING;
    control.label = label;
    control.help_rml = description;
    control.binding = UI_BINDING_CONFIG_VAR;
    control.config_var = config_var;
    control.max_length = static_cast<int32_t>(max_length);
    control.string_set_mode = UI_STRING_SET_ON_CHANGE;
    return svc_ui->pane_add_control(mod_ctx, pane, &control, nullptr);
}

ModResult build_asset_replacement_section(UiElementHandle left) {
    svc_ui->pane_add_section(mod_ctx, left, "Asset Replacement");
    if (svc_file == nullptr || svc_overlay == nullptr) {
        return svc_ui->pane_add_text(mod_ctx, left, kAssetUnavailableText, nullptr);
    }
    ModResult result = add_asset_string_control(left, "Replacement: Direct Location",
        kAssetSourceDescription, g_cvarAssetSourcePath, kAssetPathMaxLength);
    if (result != MOD_OK) return result;
    result = add_asset_string_control(left, "Replace What File", kAssetTargetDescription,
        g_cvarAssetTargetFile, kAssetPathMaxLength);
    if (result != MOD_OK) return result;
    result = add_asset_string_control(left, "Name", kAssetNameDescription, g_cvarAssetName,
        kAssetNameMaxLength);
    if (result != MOD_OK) return result;

    UiControlDesc control = UI_CONTROL_DESC_INIT;
    control.kind = UI_CONTROL_BUTTON;
    control.label = "CREATE";
    control.help_rml = "Add the replacement above to the list below.";
    control.on_pressed = create_asset_replacement;
    result = svc_ui->pane_add_control(mod_ctx, left, &control, nullptr);
    if (result != MOD_OK) return result;

    for (size_t i = 0; i < g_assetReplacements.size(); ++i) {
        AssetReplacement& asset = g_assetReplacements[i];
        const std::string label = asset.active ? asset.name : "Replacement " + std::to_string(i + 1);
        control = UI_CONTROL_DESC_INIT;
        control.kind = UI_CONTROL_DROPDOWN;
        control.label = label.c_str();
        control.help_rml = kAssetModeDescription;
        control.binding = UI_BINDING_CALLBACKS;
        control.get = asset_mode_get;
        control.set = asset_mode_set;
        control.user_data = &asset;
        control.options = kAssetModeOptions;
        control.option_count = 3;
        UiElementHandle element = 0;
        result = svc_ui->pane_add_control(mod_ctx, left, &control, &element);
        if (result != MOD_OK) return result;
        asset.control = element;
        if (!asset.active) svc_ui->elem_set_visible(mod_ctx, element, false);
    }
    return MOD_OK;
}

ModResult build_invisible_tab(ModContext*, UiWindowHandle, UiElementHandle left, UiElementHandle, void*, ModError*) {
    for (InvisibleItem& item : g_invisible) {
        UiControlDesc control = UI_CONTROL_DESC_INIT;
        control.kind = UI_CONTROL_DROPDOWN; control.label = item.label; control.help_rml = item.help;
        control.binding = UI_BINDING_CONFIG_VAR; control.config_var = item.handle;
        control.options = item.options; control.option_count = item.option_count;
        svc_ui->pane_add_control(mod_ctx, left, &control, nullptr);
    }
    return MOD_OK;
}
void on_config_window_closed(ModContext*, UiWindowHandle, void*) { g_configWindow = 0; }
ModResult build_models_page(ModContext*, UiWindowHandle, UiElementHandle left, UiElementHandle right, void*, ModError*) {
    svc_ui->pane_add_section(mod_ctx, left, "Wolf Weapons");
    UiControlDesc control = UI_CONTROL_DESC_INIT;
    control.kind = UI_CONTROL_DROPDOWN; control.label = "Mode"; control.help_rml = kWolfWeaponsDescription;
    control.binding = UI_BINDING_CONFIG_VAR; control.config_var = g_cvarWolfWeapons;
    control.options = kWolfWeaponsOptions; control.option_count = 3;
    ModResult result = svc_ui->pane_add_control(mod_ctx, left, &control, nullptr);
    if (result != MOD_OK) return result;
    svc_ui->pane_add_section(mod_ctx, left, "Invisible Equipment");
    result = build_invisible_tab(mod_ctx, 0, left, right, nullptr, nullptr);
    if (result != MOD_OK) return result;
    return build_asset_replacement_section(left);
}
ModResult build_gameplay_page(ModContext*, UiWindowHandle, UiElementHandle left, UiElementHandle, void*, ModError*) {
    svc_ui->pane_add_section(mod_ctx, left, "Dynamic FPV");
    UiControlDesc control = UI_CONTROL_DESC_INIT;
    control.kind = UI_CONTROL_DROPDOWN; control.label = "Enabled";
    control.help_rml = "In first-person view, allow moving Link with the left stick.";
    control.binding = UI_BINDING_CONFIG_VAR; control.config_var = g_cvarDynamicFpv;
    control.options = kBasicOptions; control.option_count = 2;
    ModResult result = svc_ui->pane_add_control(mod_ctx, left, &control, nullptr);
    if (result != MOD_OK) return result;
    svc_ui->pane_add_section(mod_ctx, left, "Remember Precise Location");
    control = UI_CONTROL_DESC_INIT;
    control.kind = UI_CONTROL_DROPDOWN; control.label = "Enabled";
    control.help_rml = "Remember Link's precise position when saving and loading the corresponding save it was memorized in.";
    control.binding = UI_BINDING_CONFIG_VAR; control.config_var = g_cvarRememberLocation;
    control.options = kBasicOptions; control.option_count = 2;
    result = svc_ui->pane_add_control(mod_ctx, left, &control, nullptr);
    if (result != MOD_OK) return result;
    svc_ui->pane_add_section(mod_ctx, left, "Always Portals");
    control = UI_CONTROL_DESC_INIT;
    control.kind = UI_CONTROL_DROPDOWN; control.label = "Enabled";
    control.help_rml = kAlwaysPortalsDescription;
    control.binding = UI_BINDING_CONFIG_VAR; control.config_var = g_cvarAlwaysPortals;
    control.options = kOnOffOptions; control.option_count = 2;
    return svc_ui->pane_add_control(mod_ctx, left, &control, nullptr);
}
ModResult build_cheats_page(ModContext*, UiWindowHandle, UiElementHandle left, UiElementHandle, void*, ModError*) {
    svc_ui->pane_add_section(mod_ctx, left, "Hydrogen Bomb");
    UiControlDesc control = UI_CONTROL_DESC_INIT;
    control.kind = UI_CONTROL_DROPDOWN; control.label = "Damage";
    control.help_rml = "Set Link's damage to the maximum practical value. All Attacks includes Link's attacks and player-owned bombs; While Explosions boosts only player-owned bombs. Link remains unaffected.";
    control.binding = UI_BINDING_CONFIG_VAR; control.config_var = g_cvarHydrogenBomb;
    control.options = kDamageOptions; control.option_count = 3;
    ModResult result = svc_ui->pane_add_control(mod_ctx, left, &control, nullptr);
    if (result != MOD_OK) return result;
    svc_ui->pane_add_section(mod_ctx, left, "No Hurtbox");
    control = UI_CONTROL_DESC_INIT;
    control.kind = UI_CONTROL_DROPDOWN; control.label = "Enabled";
    control.help_rml = "Link's hurtbox does not exist. Enemy and object attacks cannot register against him at all.";
    control.binding = UI_BINDING_CONFIG_VAR; control.config_var = g_cvarNoHurtbox;
    control.options = kBasicOptions; control.option_count = 2;
    result = svc_ui->pane_add_control(mod_ctx, left, &control, nullptr);
    if (result != MOD_OK) return result;
    svc_ui->pane_add_section(mod_ctx, left, "Explosives Tweaks");
    control = UI_CONTROL_DESC_INIT;
    control.kind = UI_CONTROL_DROPDOWN; control.label = "Mode";
    control.help_rml = kExplosivesTweaksDescription;
    control.binding = UI_BINDING_CONFIG_VAR; control.config_var = g_cvarExplosivesTweaks;
    control.options = kExplosivesTweaksOptions; control.option_count = 3;
    result = svc_ui->pane_add_control(mod_ctx, left, &control, nullptr);
    if (result != MOD_OK) return result;
    control = UI_CONTROL_DESC_INIT;
    control.kind = UI_CONTROL_NUMBER; control.label = "Galore: # Of Bombs";
    control.help_rml = kBombsGaloreCountDescription;
    control.binding = UI_BINDING_CONFIG_VAR; control.config_var = g_cvarBombsGaloreCount;
    control.min = kBombsGaloreMin; control.max = kBombsGaloreMax; control.step = 1;
    result = svc_ui->pane_add_control(mod_ctx, left, &control, nullptr);
    if (result != MOD_OK) return result;
    svc_ui->pane_add_section(mod_ctx, left, "Slippery Surfaces");
    control = UI_CONTROL_DESC_INIT;
    control.kind = UI_CONTROL_DROPDOWN; control.label = "Enabled";
    control.help_rml = kSlipperyDescription;
    control.binding = UI_BINDING_CONFIG_VAR; control.config_var = g_cvarSlippery;
    control.options = kOnOffOptions; control.option_count = 2;
    result = svc_ui->pane_add_control(mod_ctx, left, &control, nullptr);
    if (result != MOD_OK) return result;
    svc_ui->pane_add_section(mod_ctx, left, "Wolf Anywhere");
    control = UI_CONTROL_DESC_INIT;
    control.kind = UI_CONTROL_DROPDOWN; control.label = "Enabled";
    control.help_rml = kWolfAnywhereDescription;
    control.binding = UI_BINDING_CONFIG_VAR; control.config_var = g_cvarWolfAnywhere;
    control.options = kOnOffOptions; control.option_count = 2;
    result = svc_ui->pane_add_control(mod_ctx, left, &control, nullptr);
    if (result != MOD_OK) return result;
    svc_ui->pane_add_section(mod_ctx, left, "Unburnable Wooden Shields");
    control = UI_CONTROL_DESC_INIT;
    control.kind = UI_CONTROL_DROPDOWN; control.label = "Enabled";
    control.help_rml = kUnburnableShieldsDescription;
    control.binding = UI_BINDING_CONFIG_VAR; control.config_var = g_cvarUnburnableShields;
    control.options = kOnOffOptions; control.option_count = 2;
    result = svc_ui->pane_add_control(mod_ctx, left, &control, nullptr);
    if (result != MOD_OK) return result;
    svc_ui->pane_add_section(mod_ctx, left, "No Falloff");
    control = UI_CONTROL_DESC_INIT;
    control.kind = UI_CONTROL_DROPDOWN; control.label = "Enabled";
    control.help_rml = kNoFalloffDescription;
    control.binding = UI_BINDING_CONFIG_VAR; control.config_var = g_cvarNoFalloff;
    control.options = kOnOffOptions; control.option_count = 2;
    return svc_ui->pane_add_control(mod_ctx, left, &control, nullptr);
}
ModResult build_dev_page(ModContext*, UiWindowHandle, UiElementHandle left, UiElementHandle, void*, ModError*) {
    svc_ui->pane_add_section(mod_ctx, left, "Logging");
    UiControlDesc control = UI_CONTROL_DESC_INIT;
    control.kind = UI_CONTROL_DROPDOWN; control.label = "Enable Logging";
    control.help_rml = "Report traces and results. Barely 0.1-1% FPS/Disk Write/Memory saved when disabling.";
    control.binding = UI_BINDING_CONFIG_VAR; control.config_var = g_cvarLogging;
    control.options = kBasicOptions; control.option_count = 2;
    return svc_ui->pane_add_control(mod_ctx, left, &control, nullptr);
}
void on_open_config(ModContext*, void*) {
    if (g_configWindow) return;
    UiTabDesc tabs[4] = {UI_TAB_DESC_INIT, UI_TAB_DESC_INIT, UI_TAB_DESC_INIT, UI_TAB_DESC_INIT};
    tabs[0].title = "Models"; tabs[0].build = build_models_page;
    tabs[1].title = "Gameplay"; tabs[1].build = build_gameplay_page;
    tabs[2].title = "Cheats"; tabs[2].build = build_cheats_page;
    tabs[3].title = "Dev"; tabs[3].build = build_dev_page;
    UiWindowDesc desc = UI_WINDOW_DESC_INIT; desc.tabs = tabs; desc.tab_count = 4; desc.on_closed = on_config_window_closed;
    svc_ui->window_push(mod_ctx, &desc, &g_configWindow);
}
void on_wolf_weapons_changed(ModContext*, ConfigVarHandle, const ConfigVarValue* value, const ConfigVarValue*, void*) {
    const int mode = value ? static_cast<int>(value->int_value) : WOLF_WEAPONS_OFF;
    g_wolfWeaponsMode = mode >= WOLF_WEAPONS_OFF && mode <= WOLF_WEAPONS_SAFE ? mode : WOLF_WEAPONS_OFF;
    if (g_wolfWeaponsMode != WOLF_WEAPONS_SAFE) restore_midna_shadow();
    sync_transform_level();
}
void on_dynamic_fpv_changed(ModContext*, ConfigVarHandle, const ConfigVarValue* value, const ConfigVarValue*, void*) {
    g_dynamicFpv = value && value->int_value != 0;
}
void on_remember_location_changed(ModContext*, ConfigVarHandle, const ConfigVarValue* value, const ConfigVarValue*, void*) {
    g_rememberLocation = value && value->int_value != 0;
    if (!g_rememberLocation) { g_pendingLocationSave = {}; g_loadedLocation = {}; }
}
void on_hydrogen_bomb_changed(ModContext*, ConfigVarHandle, const ConfigVarValue* value, const ConfigVarValue*, void*) {
    const int mode = value ? static_cast<int>(value->int_value) : DAMAGE_OFF;
    g_hydrogenBombMode = mode >= DAMAGE_OFF && mode <= DAMAGE_EXPLOSIONS ? mode : DAMAGE_OFF;
}
void on_logging_changed(ModContext*, ConfigVarHandle, const ConfigVarValue* value, const ConfigVarValue*, void*) {
    g_logging = value && value->int_value != 0;
}
void on_no_hurtbox_changed(ModContext*, ConfigVarHandle, const ConfigVarValue* value, const ConfigVarValue*, void*) {
    g_noHurtbox = value && value->int_value != 0;
}
void on_explosives_tweaks_changed(ModContext*, ConfigVarHandle, const ConfigVarValue* value, const ConfigVarValue*, void*) {
    const int mode = value ? static_cast<int>(value->int_value) : EXPLOSIVES_OFF;
    g_explosivesTweaksMode = mode >= EXPLOSIVES_OFF && mode <= EXPLOSIVES_BOMBS_GALORE ? mode : EXPLOSIVES_OFF;
    s_bombPull = {};
    s_bombCounters = {};
}
void on_bombs_galore_count_changed(ModContext*, ConfigVarHandle, const ConfigVarValue* value, const ConfigVarValue*, void*) {
    const int count = value ? static_cast<int>(value->int_value) : kBombsGaloreDefault;
    g_bombsGaloreCount = count < kBombsGaloreMin ? kBombsGaloreMin : (count > kBombsGaloreMax ? kBombsGaloreMax : count);
}
void on_always_portals_changed(ModContext*, ConfigVarHandle, const ConfigVarValue* value, const ConfigVarValue*, void*) {
    g_alwaysPortals = value && value->int_value != 0;
    if (!g_alwaysPortals) g_forcePortals = false;
}
void on_slippery_changed(ModContext*, ConfigVarHandle, const ConfigVarValue* value, const ConfigVarValue*, void*) {
    g_slippery = value && value->int_value != 0;
    if (!g_slippery) g_savedGndPolyCodeValid = false;
}
void on_wolf_anywhere_changed(ModContext*, ConfigVarHandle, const ConfigVarValue* value, const ConfigVarValue*, void*) {
    g_wolfAnywhere = value && value->int_value != 0;
}
void on_unburnable_shields_changed(ModContext*, ConfigVarHandle, const ConfigVarValue* value, const ConfigVarValue*, void*) {
    g_unburnableShields = value && value->int_value != 0;
}
void on_no_falloff_changed(ModContext*, ConfigVarHandle, const ConfigVarValue* value, const ConfigVarValue*, void*) {
    g_noFalloff = value && value->int_value != 0;
}

HookAction slippery_pre(ModContext*, void* args, void*, void*) {
    if (!g_slippery) return HOOK_CONTINUE;
    auto* link = mods::arg<daAlink_c*>(args, 0);
    if (!link || link->mGndPolySpecialCode == dBgW_SPCODE_ICE) return HOOK_CONTINUE;
    g_savedGndPolyCode = link->mGndPolySpecialCode;
    g_savedGndPolyCodeValid = true;
    link->mGndPolySpecialCode = dBgW_SPCODE_ICE;
    return HOOK_CONTINUE;
}
void slippery_post(ModContext*, void* args, void*, void*) {
    if (!g_savedGndPolyCodeValid) return;
    g_savedGndPolyCodeValid = false;
    if (auto* link = mods::arg<daAlink_c*>(args, 0)) link->mGndPolySpecialCode = g_savedGndPolyCode;
}
HookAction wolf_anywhere_taro_wait_post(ModContext*, void* args, void*, void*) {
    if (!g_wolfAnywhere) return HOOK_CONTINUE;
    auto* taro = mods::arg<daNpc_Taro_c*>(args, 0);
    if (taro && taro->mType == daNpc_Taro_c::TYPE_8 && taro->mEvtNo == 0x15) taro->mEvtNo = 0;
    return HOOK_CONTINUE;
}
HookAction unburnable_shields_damage_post(ModContext*, void* args, void*, void*) {
    if (!g_unburnableShields) return HOOK_CONTINUE;
    if (auto* link = mods::arg<daAlink_c*>(args, 0)) link->field_0x2fcb = 0;
    return HOOK_CONTINUE;
}
HookAction unburnable_shields_arrow_pre(ModContext*, void* args, void*, void*) {
    if (!g_unburnableShields) return HOOK_CONTINUE;
    if (mods::arg<int>(args, 1) != 0) mods::arg_ref<int>(args, 1) = 0;
    return HOOK_CONTINUE;
}
HookAction no_falloff_arrow_pre(ModContext*, void* args, void*, void*) {
    if (!g_noFalloff) return HOOK_CONTINUE;
    auto* arrow = mods::arg<daArrow_c*>(args, 0);
    if (!arrow) return HOOK_CONTINUE;
    fopAcM_SetGravity(arrow, 0.0f);
    if (arrow->mFlyMax < kNoFalloffFlyMax) arrow->mFlyMax = kNoFalloffFlyMax;
    return HOOK_CONTINUE;
}

HookAction field_map_create(ModContext*, void*, void*, void*) {
    g_forcePortals = g_alwaysPortals;
    return HOOK_CONTINUE;
}
HookAction field_map_all_init(ModContext*, void* args, void*, void*) {
    if (!g_forcePortals) return HOOK_CONTINUE;
    g_forcePortals = false;
    auto* map = mods::arg<dMenu_Fmap_c*>(args, 0);
    if (map && dComIfGs_isEventBit(dSv_event_flag_c::M_021)) map->mIsWarpMap = true;
    return HOOK_CONTINUE;
}
ModResult build_panel(ModContext*, UiElementHandle panel, void*, ModError*) {
    svc_ui->pane_add_section(mod_ctx, panel, "Mod Configurations");
    UiControlDesc control = UI_CONTROL_DESC_INIT;
    control.kind = UI_CONTROL_BUTTON; control.label = "Configure...";
    control.help_rml = ""; control.on_pressed = on_open_config;
    return svc_ui->pane_add_control(mod_ctx, panel, &control, nullptr);
}
}

extern "C" {
MOD_EXPORT ModResult mod_initialize(ModError* error) {
    ConfigVarDesc desc = CONFIG_VAR_DESC_INIT;
    desc.name = "wolfWeapons"; desc.type = CONFIG_VAR_INT; desc.default_int = 0;
    ModResult result = svc_config->register_var(mod_ctx, &desc, &g_cvarWolfWeapons);
    if (result != MOD_OK) return mods::set_error(error, result, "failed to register wolfWeapons option");
    int64_t value = 0;
    if (svc_config->get_int(mod_ctx, g_cvarWolfWeapons, &value) == MOD_OK) {
        ConfigVarValue current{};
        current.int_value = value;
        on_wolf_weapons_changed(nullptr, 0, &current, nullptr, nullptr);
    }
    result = svc_config->subscribe(mod_ctx, g_cvarWolfWeapons, on_wolf_weapons_changed, nullptr, nullptr);
    if (result != MOD_OK) return mods::set_error(error, result, "failed to watch wolfWeapons option");

    desc = CONFIG_VAR_DESC_INIT; desc.name = "dynamicFpv"; desc.type = CONFIG_VAR_INT; desc.default_int = 0;
    result = svc_config->register_var(mod_ctx, &desc, &g_cvarDynamicFpv);
    if (result != MOD_OK) return mods::set_error(error, result, "failed to register dynamicFpv option");
    value = 0;
    if (svc_config->get_int(mod_ctx, g_cvarDynamicFpv, &value) == MOD_OK) g_dynamicFpv = value != 0;
    result = svc_config->subscribe(mod_ctx, g_cvarDynamicFpv, on_dynamic_fpv_changed, nullptr, nullptr);
    if (result != MOD_OK) return mods::set_error(error, result, "failed to watch dynamicFpv option");

    desc = CONFIG_VAR_DESC_INIT; desc.name = "rememberPreciseLocation"; desc.type = CONFIG_VAR_INT; desc.default_int = 0;
    result = svc_config->register_var(mod_ctx, &desc, &g_cvarRememberLocation);
    if (result != MOD_OK) return mods::set_error(error, result, "failed to register rememberPreciseLocation option");
    value = 0;
    if (svc_config->get_int(mod_ctx, g_cvarRememberLocation, &value) == MOD_OK) g_rememberLocation = value != 0;
    result = svc_config->subscribe(mod_ctx, g_cvarRememberLocation, on_remember_location_changed, nullptr, nullptr);
    if (result != MOD_OK) return mods::set_error(error, result, "failed to watch rememberPreciseLocation option");

    desc = CONFIG_VAR_DESC_INIT; desc.name = "hydrogenBombDamage"; desc.type = CONFIG_VAR_INT; desc.default_int = DAMAGE_OFF;
    result = svc_config->register_var(mod_ctx, &desc, &g_cvarHydrogenBomb);
    if (result != MOD_OK) return mods::set_error(error, result, "failed to register hydrogenBombDamage option");
    value = DAMAGE_OFF;
    if (svc_config->get_int(mod_ctx, g_cvarHydrogenBomb, &value) == MOD_OK) {
        ConfigVarValue current{};
        current.int_value = value;
        on_hydrogen_bomb_changed(nullptr, 0, &current, nullptr, nullptr);
    }
    result = svc_config->subscribe(mod_ctx, g_cvarHydrogenBomb, on_hydrogen_bomb_changed, nullptr, nullptr);
    if (result != MOD_OK) return mods::set_error(error, result, "failed to watch hydrogenBombDamage option");

    desc = CONFIG_VAR_DESC_INIT; desc.name = "enableLogging"; desc.type = CONFIG_VAR_INT; desc.default_int = 1;
    result = svc_config->register_var(mod_ctx, &desc, &g_cvarLogging);
    if (result != MOD_OK) return mods::set_error(error, result, "failed to register enableLogging option");
    value = 1;
    if (svc_config->get_int(mod_ctx, g_cvarLogging, &value) == MOD_OK) g_logging = value != 0;
    result = svc_config->subscribe(mod_ctx, g_cvarLogging, on_logging_changed, nullptr, nullptr);
    if (result != MOD_OK) return mods::set_error(error, result, "failed to watch enableLogging option");

    desc = CONFIG_VAR_DESC_INIT; desc.name = "noHurtbox"; desc.type = CONFIG_VAR_INT; desc.default_int = 0;
    result = svc_config->register_var(mod_ctx, &desc, &g_cvarNoHurtbox);
    if (result != MOD_OK) return mods::set_error(error, result, "failed to register noHurtbox option");
    value = 0;
    if (svc_config->get_int(mod_ctx, g_cvarNoHurtbox, &value) == MOD_OK) g_noHurtbox = value != 0;
    result = svc_config->subscribe(mod_ctx, g_cvarNoHurtbox, on_no_hurtbox_changed, nullptr, nullptr);
    if (result != MOD_OK) return mods::set_error(error, result, "failed to watch noHurtbox option");

    desc = CONFIG_VAR_DESC_INIT; desc.name = "explosivesTweaks"; desc.type = CONFIG_VAR_INT; desc.default_int = EXPLOSIVES_OFF;
    result = svc_config->register_var(mod_ctx, &desc, &g_cvarExplosivesTweaks);
    if (result != MOD_OK) return mods::set_error(error, result, "failed to register explosivesTweaks option");
    value = EXPLOSIVES_OFF;
    if (svc_config->get_int(mod_ctx, g_cvarExplosivesTweaks, &value) == MOD_OK) {
        ConfigVarValue current{};
        current.int_value = value;
        on_explosives_tweaks_changed(nullptr, 0, &current, nullptr, nullptr);
    }
    result = svc_config->subscribe(mod_ctx, g_cvarExplosivesTweaks, on_explosives_tweaks_changed, nullptr, nullptr);
    if (result != MOD_OK) return mods::set_error(error, result, "failed to watch explosivesTweaks option");

    desc = CONFIG_VAR_DESC_INIT; desc.name = "bombsGaloreCount"; desc.type = CONFIG_VAR_INT; desc.default_int = kBombsGaloreDefault;
    result = svc_config->register_var(mod_ctx, &desc, &g_cvarBombsGaloreCount);
    if (result != MOD_OK) return mods::set_error(error, result, "failed to register bombsGaloreCount option");
    value = kBombsGaloreDefault;
    if (svc_config->get_int(mod_ctx, g_cvarBombsGaloreCount, &value) == MOD_OK) {
        ConfigVarValue current{};
        current.int_value = value;
        on_bombs_galore_count_changed(nullptr, 0, &current, nullptr, nullptr);
        if (value != g_bombsGaloreCount) {
            result = svc_config->set_int(mod_ctx, g_cvarBombsGaloreCount, g_bombsGaloreCount);
            if (result != MOD_OK) return mods::set_error(error, result, "failed to clamp bombsGaloreCount option");
        }
    }
    result = svc_config->subscribe(mod_ctx, g_cvarBombsGaloreCount, on_bombs_galore_count_changed, nullptr, nullptr);
    if (result != MOD_OK) return mods::set_error(error, result, "failed to watch bombsGaloreCount option");

    desc = CONFIG_VAR_DESC_INIT; desc.name = "alwaysPortals"; desc.type = CONFIG_VAR_INT; desc.default_int = 0;
    result = svc_config->register_var(mod_ctx, &desc, &g_cvarAlwaysPortals);
    if (result != MOD_OK) return mods::set_error(error, result, "failed to register alwaysPortals option");
    value = 0;
    if (svc_config->get_int(mod_ctx, g_cvarAlwaysPortals, &value) == MOD_OK) {
        ConfigVarValue current{};
        current.int_value = value;
        on_always_portals_changed(nullptr, 0, &current, nullptr, nullptr);
    }
    result = svc_config->subscribe(mod_ctx, g_cvarAlwaysPortals, on_always_portals_changed, nullptr, nullptr);
    if (result != MOD_OK) return mods::set_error(error, result, "failed to watch alwaysPortals option");

    desc = CONFIG_VAR_DESC_INIT; desc.name = "slipperySurfaces"; desc.type = CONFIG_VAR_INT; desc.default_int = 0;
    result = svc_config->register_var(mod_ctx, &desc, &g_cvarSlippery);
    if (result != MOD_OK) return mods::set_error(error, result, "failed to register slipperySurfaces option");
    value = 0;
    if (svc_config->get_int(mod_ctx, g_cvarSlippery, &value) == MOD_OK) {
        ConfigVarValue current{};
        current.int_value = value;
        on_slippery_changed(nullptr, 0, &current, nullptr, nullptr);
    }
    result = svc_config->subscribe(mod_ctx, g_cvarSlippery, on_slippery_changed, nullptr, nullptr);
    if (result != MOD_OK) return mods::set_error(error, result, "failed to watch slipperySurfaces option");

    desc = CONFIG_VAR_DESC_INIT; desc.name = "wolfAnywhere"; desc.type = CONFIG_VAR_INT; desc.default_int = 0;
    result = svc_config->register_var(mod_ctx, &desc, &g_cvarWolfAnywhere);
    if (result != MOD_OK) return mods::set_error(error, result, "failed to register wolfAnywhere option");
    value = 0;
    if (svc_config->get_int(mod_ctx, g_cvarWolfAnywhere, &value) == MOD_OK) {
        ConfigVarValue current{};
        current.int_value = value;
        on_wolf_anywhere_changed(nullptr, 0, &current, nullptr, nullptr);
    }
    result = svc_config->subscribe(mod_ctx, g_cvarWolfAnywhere, on_wolf_anywhere_changed, nullptr, nullptr);
    if (result != MOD_OK) return mods::set_error(error, result, "failed to watch wolfAnywhere option");

    desc = CONFIG_VAR_DESC_INIT; desc.name = "unburnableWoodenShields"; desc.type = CONFIG_VAR_INT; desc.default_int = 0;
    result = svc_config->register_var(mod_ctx, &desc, &g_cvarUnburnableShields);
    if (result != MOD_OK) return mods::set_error(error, result, "failed to register unburnableWoodenShields option");
    value = 0;
    if (svc_config->get_int(mod_ctx, g_cvarUnburnableShields, &value) == MOD_OK) {
        ConfigVarValue current{};
        current.int_value = value;
        on_unburnable_shields_changed(nullptr, 0, &current, nullptr, nullptr);
    }
    result = svc_config->subscribe(mod_ctx, g_cvarUnburnableShields, on_unburnable_shields_changed, nullptr, nullptr);
    if (result != MOD_OK) return mods::set_error(error, result, "failed to watch unburnableWoodenShields option");

    desc = CONFIG_VAR_DESC_INIT; desc.name = "noArrowFalloff"; desc.type = CONFIG_VAR_INT; desc.default_int = 0;
    result = svc_config->register_var(mod_ctx, &desc, &g_cvarNoFalloff);
    if (result != MOD_OK) return mods::set_error(error, result, "failed to register noArrowFalloff option");
    value = 0;
    if (svc_config->get_int(mod_ctx, g_cvarNoFalloff, &value) == MOD_OK) {
        ConfigVarValue current{};
        current.int_value = value;
        on_no_falloff_changed(nullptr, 0, &current, nullptr, nullptr);
    }
    result = svc_config->subscribe(mod_ctx, g_cvarNoFalloff, on_no_falloff_changed, nullptr, nullptr);
    if (result != MOD_OK) return mods::set_error(error, result, "failed to watch noArrowFalloff option");

    desc = CONFIG_VAR_DESC_INIT; desc.name = "assetReplacements"; desc.type = CONFIG_VAR_STRING;
    result = svc_config->register_var(mod_ctx, &desc, &g_cvarAssetReplacements);
    if (result != MOD_OK) return mods::set_error(error, result, "failed to register assetReplacements option");
    load_asset_replacements(config_string_value(g_cvarAssetReplacements));

    desc = CONFIG_VAR_DESC_INIT; desc.name = "assetSourcePath"; desc.type = CONFIG_VAR_STRING;
    result = svc_config->register_var(mod_ctx, &desc, &g_cvarAssetSourcePath);
    if (result != MOD_OK) return mods::set_error(error, result, "failed to register assetSourcePath option");

    desc = CONFIG_VAR_DESC_INIT; desc.name = "assetTargetFile"; desc.type = CONFIG_VAR_STRING;
    result = svc_config->register_var(mod_ctx, &desc, &g_cvarAssetTargetFile);
    if (result != MOD_OK) return mods::set_error(error, result, "failed to register assetTargetFile option");

    desc = CONFIG_VAR_DESC_INIT; desc.name = "assetName"; desc.type = CONFIG_VAR_STRING;
    result = svc_config->register_var(mod_ctx, &desc, &g_cvarAssetName);
    if (result != MOD_OK) return mods::set_error(error, result, "failed to register assetName option");

    if (svc_file != nullptr && svc_overlay != nullptr) {
        bool changed = false;
        for (AssetReplacement& asset : g_assetReplacements) {
            if (!asset.active || !asset.enabled) continue;
            if (apply_asset_overlay(asset) == MOD_OK) continue;
            asset.enabled = false;
            changed = true;
            if (g_logging) mods::log::warn("could not restore the asset replacement '{}'", asset.name);
        }
        if (changed) save_asset_replacements();
    }

    for (InvisibleItem& item : g_invisible) {
        ConfigVarDesc itemDesc = CONFIG_VAR_DESC_INIT; itemDesc.name = item.name; itemDesc.type = CONFIG_VAR_INT; itemDesc.default_int = 0;
        result = svc_config->register_var(mod_ctx, &itemDesc, &item.handle);
        if (result != MOD_OK) return mods::set_error(error, result, "failed to register an Invisible Equipment option");
        int64_t itemValue = 0;
        if (svc_config->get_int(mod_ctx, item.handle, &itemValue) == MOD_OK) item.mode = static_cast<int>(itemValue);
        result = svc_config->subscribe(mod_ctx, item.handle, on_invisible_changed, &item, nullptr);
        if (result != MOD_OK) return mods::set_error(error, result, "failed to watch an Invisible Equipment option");
    }

    mods::hook::add_pre<LinkModelDraw>(svc_hook, hide_link_model);
    mods::hook::add_pre<CrodDraw>(svc_hook, hide_crod_draw);
    mods::hook::add_pre<SpinnerDraw>(svc_hook, hide_spinner_draw);
    mods::hook::add_pre<ArrowDraw>(svc_hook, hide_arrow_draw);
    result = mods::hook::add_post<WolfSwordDraw>(svc_hook, keepWolfSwordVisible);
    if (result != MOD_OK) return mods::set_error(error, result, "failed sword visibility");
    result = mods::hook::add_post<WolfShieldDraw>(svc_hook, keepWolfShieldVisible);
    if (result != MOD_OK) return mods::set_error(error, result, "failed shield visibility");
    mods::hook::add_pre<OnTransformLV>(svc_hook, on_transform_lv_on_pre);
    mods::hook::add_pre<OffTransformLV>(svc_hook, on_transform_lv_off_pre);
    mods::hook::add_pre<SaveToCard>(svc_hook, on_save_to_card_pre);
    mods::hook::add_post<SaveToCard>(svc_hook, on_save_to_card_post);
    mods::hook::add_pre<CameraUpdatePad>(svc_hook, cstick_save);
    mods::hook::add_post<CameraUpdatePad>(svc_hook, cstick_restore);
    mods::hook::add_pre<LinkCameraLook>(svc_hook, cstick_replace);
    mods::hook::add_post<LinkCameraLook>(svc_hook, cam_look);
    mods::hook::add_post<LinkSubjectivity>(svc_hook, movement_speed);

    result = mods::hook::add_pre<CcAtCheck>(svc_hook, cc_at_check_pre);
    if (result != MOD_OK) return mods::set_error(error, result, "failed to hook actor damage context");
    result = mods::hook::add_post<CcAtCheck>(svc_hook, cc_at_check_post);
    if (result != MOD_OK) return mods::set_error(error, result, "failed to restore actor damage context");
    result = mods::hook::add_post<AtPowerCheck>(svc_hook, boost_player_damage);
    if (result != MOD_OK) return mods::set_error(error, result, "failed to hook Link attack damage");
    result = mods::hook::add_post<LinkSetCollision>(svc_hook, no_hurtbox_post);
    if (result != MOD_OK) return mods::set_error(error, result, "failed to hook Link hurtbox");
    result = mods::hook::add_pre<MidnaDraw>(svc_hook, midna_draw);
    if (result != MOD_OK) return mods::set_error(error, result, "failed to hook Midna draw");
    result = mods::hook::add_pre<CheckNewItemChange>(svc_hook, check_new_item_change_pre);
    if (result != MOD_OK) return mods::set_error(error, result, "failed to hook bomb selection limits");
    result = mods::hook::add_post<CheckNewItemChange>(svc_hook, check_new_item_change_post);
    if (result != MOD_OK) return mods::set_error(error, result, "failed to restore bomb selection counters");
    result = mods::hook::add_pre<SetItemActor>(svc_hook, set_item_actor_pre);
    if (result != MOD_OK) return mods::set_error(error, result, "failed to hook bomb pull");
    result = mods::hook::add_post<SetItemActor>(svc_hook, set_item_actor_post);
    if (result != MOD_OK) return mods::set_error(error, result, "failed to spawn extra bombs");
    result = mods::hook::add_pre<FieldMapCreate>(svc_hook, field_map_create);
    if (result != MOD_OK) return mods::set_error(error, result, "failed to hook field map opening");
    result = mods::hook::add_pre<FieldMapAllInit>(svc_hook, field_map_all_init);
    if (result != MOD_OK) return mods::set_error(error, result, "failed to hook field map portals");
    result = mods::hook::add_pre<LinkIceSlip>(svc_hook, slippery_pre);
    if (result != MOD_OK) return mods::set_error(error, result, "failed to hook ice slip");
    result = mods::hook::add_post<LinkIceSlip>(svc_hook, slippery_post);
    if (result != MOD_OK) return mods::set_error(error, result, "failed to restore ground type after ice slip");
    result = mods::hook::add_post<TaroWait>(svc_hook, wolf_anywhere_taro_wait_post);
    if (result != MOD_OK) return mods::set_error(error, result, "failed to hook Talo's wolf detection");
    result = mods::hook::add_post<LinkDamageAction>(svc_hook, unburnable_shields_damage_post);
    if (result != MOD_OK) return mods::set_error(error, result, "failed to hook wooden shield burn damage");
    result = mods::hook::add_pre<LinkArrowShield>(svc_hook, unburnable_shields_arrow_pre);
    if (result != MOD_OK) return mods::set_error(error, result, "failed to hook burning arrows in wooden shields");
    result = mods::hook::add_pre<ArrowMove>(svc_hook, no_falloff_arrow_pre);
    if (result != MOD_OK) return mods::set_error(error, result, "failed to hook arrow falloff");

    if (svc_save != nullptr) {
        result = svc_save->observe_saves(mod_ctx, on_save_replaced, on_save_replaced, nullptr, nullptr, nullptr);
        if (result != MOD_OK) log_warn("could not observe Wolf Weapons save events");
        result = mods::hook::add_pre<SaveMemoryToCard>(svc_hook, on_memory_to_card_pre);
        if (result != MOD_OK) return mods::set_error(error, result, "failed to hook save memory for precise location");
        result = mods::hook::add_pre<StartStage>(svc_hook, on_start_stage_pre);
        if (result != MOD_OK) return mods::set_error(error, result, "failed to hook stage start for precise location");
        result = mods::hook::add_post<StartStage>(svc_hook, on_start_stage_post);
        if (result != MOD_OK) return mods::set_error(error, result, "failed to hook stage start completion for precise location");
        result = svc_save->observe_saves(mod_ctx, on_new_location_save, on_location_save_loaded,
            on_location_save_written, nullptr, &g_locationSaveObserver);
        if (result != MOD_OK) return mods::set_error(error, result, "failed to observe saves for precise location");
    } else log_warn("Save service unavailable; Remember Precise Location will not work");

    UiModsPanelDesc panel = UI_MODS_PANEL_DESC_INIT; panel.build = build_panel;
    result = svc_ui->register_mods_panel(mod_ctx, &panel);
    if (result != MOD_OK) return mods::set_error(error, result, "failed to register mod panel");
    log_info("RixsAlterations initialized");
    return MOD_OK;
}

MOD_EXPORT ModResult mod_update(ModError*) {
    sync_transform_level();
    if (g_unburnableShields) {
        if (daAlink_c* link = daAlink_getAlinkActorClass()) link->field_0x2fcb = 0;
    }
    return MOD_OK;
}

MOD_EXPORT ModResult mod_shutdown(ModError*) {
    cstick_restore(nullptr, nullptr, nullptr, nullptr);
    cam_look(nullptr, nullptr, nullptr, nullptr);
    if (svc_save && g_locationSaveObserver != 0) {
        const ModResult result = svc_save->unobserve_saves(mod_ctx, g_locationSaveObserver);
        if (result != MOD_OK) return result;
        g_locationSaveObserver = 0;
    }
    g_pendingLocationSave = {};
    g_loadedLocation = {};
    g_rememberLocation = false;
    g_logging = true;
    g_noHurtbox = false;
    g_dynamicFpv = false;
    g_hydrogenBombMode = DAMAGE_OFF;
    g_damageContextDepth = 0;
    g_explosivesTweaksMode = EXPLOSIVES_OFF;
    g_bombsGaloreCount = kBombsGaloreDefault;
    for (AssetReplacement& asset : g_assetReplacements) {
        remove_asset_overlay(asset);
        asset = AssetReplacement{};
    }
    g_alwaysPortals = false;
    g_forcePortals = false;
    s_bombPull = {};
    s_bombCounters = {};
    g_wolfWeaponsMode = WOLF_WEAPONS_OFF;
    g_slippery = false;
    g_wolfAnywhere = false;
    g_unburnableShields = false;
    g_noFalloff = false;
    g_savedGndPolyCodeValid = false;
    sync_transform_level();
    restore_midna_shadow();
    g_forcing = false;
    g_savePatched = false;
    g_cvarWolfWeapons = 0;
    g_cvarDynamicFpv = 0;
    g_cvarRememberLocation = 0;
    g_cvarHydrogenBomb = 0;
    g_cvarLogging = 0;
    g_cvarNoHurtbox = 0;
    g_cvarExplosivesTweaks = 0;
    g_cvarBombsGaloreCount = 0;
    g_cvarAlwaysPortals = 0;
    g_cvarSlippery = 0;
    g_cvarWolfAnywhere = 0;
    g_cvarUnburnableShields = 0;
    g_cvarNoFalloff = 0;
    g_cvarAssetReplacements = 0;
    g_cvarAssetSourcePath = 0;
    g_cvarAssetTargetFile = 0;
    g_cvarAssetName = 0;
    for (InvisibleItem& item : g_invisible) { item.mode = HIDE_OFF; item.handle = 0; }
    return MOD_OK;
}
}

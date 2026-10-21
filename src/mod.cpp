#include "mods/service.hpp"
#include "mods/svc/config.h"
#include "mods/svc/hook.hpp"
#include "mods/svc/host.h"
#include "mods/svc/log.hpp"
#include "mods/svc/save.h"
#include "mods/svc/ui.h"

#include <cstdio>
#include <string>

#include "d/actor/d_a_alink.h"
#include "d/actor/d_a_crod.h"
#include "d/actor/d_a_spinner.h"
#include "d/actor/d_a_obj_iceleaf.h"
#include "d/d_com_inf_game.h"
#include "d/d_save.h"
#include "f_op/f_op_actor_mng.h"
#include "f_pc/f_pc_manager.h"

DEFINE_MOD();

IMPORT_SERVICE(LogService, svc_log);
IMPORT_SERVICE(HookService, svc_hook);
IMPORT_SERVICE(ConfigService, svc_config);
IMPORT_SERVICE(UiService, svc_ui);
IMPORT_SERVICE(HostService, svc_host);
IMPORT_OPTIONAL_SERVICE(SaveService, svc_save);

// Hook targets
DEFINE_HOOK_SYMBOL("daAlink_c::checkSwordDraw", bool(daAlink_c*), WolfSwordDraw);
DEFINE_HOOK_SYMBOL("daAlink_c::checkShieldDraw", bool(daAlink_c*), WolfShieldDraw);

DEFINE_HOOK(&dSv_player_status_b_c::onTransformLV, OnTransformLV);
DEFINE_HOOK(&dSv_player_status_b_c::offTransformLV, OffTransformLV);

DEFINE_HOOK(&dSv_info_c::memory_to_card, SaveToCard);

DEFINE_HOOK(&daAlink_c::checkSnowCode, SnowCode);

DEFINE_HOOK(&daAlink_c::modelDraw, LinkModelDraw);
DEFINE_HOOK(&daCrod_c::draw, CrodDraw);
DEFINE_HOOK(&daSpinner_c::draw, SpinnerDraw);

namespace {
constexpr int kTransformLevel = 3;

// --- Setting Descriptions  ------------------------------------------------------------------------------

constexpr const char* kWolfWeaponsDescription =
    "Forces Wolf form to have weapons on the model's back just like the Ordon as Wolf segment. "
    "Also forces Transform Level 3 (Midna is not on back.) Charge attack will be unavailable. Neither will opening doors as Wolf nor tackling Ganon.";

constexpr const char* kIceLeafDescription =
    "Forces Link to go into the Ice-Leafing action. Will not work with Wolf Link.";

constexpr const char* kInvisibleDescription =
    "Makes equipment not visible on the client, may be useful for specific player models. Casted shadows may still show the item visible.";

struct InvisibleItem {
    const char* name;
    const char* label;
    const char* help;
    ConfigVarHandle handle;
    bool hidden;
};

enum InvisibleIndex {
    INVIS_SWORD,
    INVIS_SHIELD,
    INVIS_DOMINION,
    INVIS_BOW,
    INVIS_BALL_CHAIN,
    INVIS_CLAWSHOT,
    INVIS_HORSE_CALL,
    INVIS_SPINNER,
    INVIS_BOOMERANG,
    INVIS_COUNT
};

InvisibleItem g_invisible[INVIS_COUNT] = {
    {"invisibleSword", "Sword", "Hides the sword and its sheath. Light Sword particles still render.", 0, false},
    {"invisibleShield", "Shield", "Hides the shield.", 0, false},
    {"invisibleDominionRod", "Dominion Rod",
        "Hides the Dominion Rod (unpowered and powered) and the energy ball it throws.", 0, false},
    {"invisibleBow", "Hero's Bow", "Hides the Hero's Bow while it is held.", 0, false},
    {"invisibleBallAndChain", "Ball and Chain",
        "Hides the Ball and Chain in hand. The chain itself is still drawn.", 0, false},
    {"invisibleClawshot", "Clawshot(s)",
        "Hides the Clawshot and the Double Clawshots. The chain itself is still drawn.", 0, false},
    {"invisibleHorseCall", "Horse Call", "Hides the Horse Call while it is held.", 0, false},
    {"invisibleSpinner", "Spinner", "Hides the Spinner.", 0, false},
    {"invisibleGaleBoomerang", "Gale Boomerang",
        "Hides the Gale Boomerang while it is held. In flight it is still drawn.", 0, false},
};

UiWindowHandle g_invisibleWindow = 0;

constexpr int kLeafSpawnTimeout = 600;
constexpr int kLeafCooldown = 30;
constexpr int kLeafQuickFrames = 45;
constexpr int kLeafMaxQuickFails = 3;
constexpr int kLeafStableFrames = 300;
constexpr int kGuardReleaseFrames = 60;

ConfigVarHandle g_cvarWolfWeapons = 0;
ConfigVarHandle g_cvarIceLeaf = 0;

bool g_iceLeaf = false;
bool g_leafForced = false;
fpc_ProcID g_leafId = fpcM_ERROR_PROCESS_ID_e;
bool g_leafAbandoned = false;
int g_leafWait = 0;
int g_leafCooldown = 0;
int g_leafRideFrames = 0;
int g_leafQuickFails = 0;

std::string g_dataDir;
bool g_guardArmed = false;
int g_guardRelease = 0;
unsigned g_frame = 0;
bool g_linkSeen = false;
bool g_haveStartCheck = false;
unsigned g_lastStartBits = 0;

bool g_wolfWeapons = false;
bool g_forcing = false;
bool g_originalLv3 = false;
bool g_selfWrite = false;
bool g_savePatched = false;


void set_transform_lv3(bool on) {
    g_selfWrite = true;
    if (on) {
        dComIfGs_onTransformLV(kTransformLevel);
    } else {
        dComIfGs_offTransformLV(kTransformLevel);
    }
    g_selfWrite = false;
}

void sync_transform_level() {
    if (g_wolfWeapons) {
        if (dComIfGp_getLinkPlayer() == nullptr) {
            return;
        }
        if (!g_forcing) {
            g_originalLv3 = dComIfGs_isTransformLV(kTransformLevel) != 0;
            g_forcing = true;
            mods::log::info("Wolf Weapons: keeping Transform Level 3 flag clear (originally {})",
                g_originalLv3 ? "set" : "not set");
        }
        if (dComIfGs_isTransformLV(kTransformLevel)) {
            set_transform_lv3(false);
        }
    } else if (g_forcing) {
        g_forcing = false;
        if (g_originalLv3 && !dComIfGs_isTransformLV(kTransformLevel)) {
            set_transform_lv3(true);
        }
        mods::log::info("Wolf Weapons: restored Transform Level 3 (originally {})",
            g_originalLv3 ? "set" : "not set");
    }
}

HookAction on_transform_lv_on_pre(ModContext*, void* args, void*, void*) {
    if (g_forcing && !g_selfWrite && mods::arg<int>(args, 1) == kTransformLevel) {
        g_originalLv3 = true;
        return HOOK_SKIP_ORIGINAL;
    }
    return HOOK_CONTINUE;
}

HookAction on_transform_lv_off_pre(ModContext*, void* args, void*, void*) {
    if (g_forcing && !g_selfWrite && mods::arg<int>(args, 1) == kTransformLevel) {
        g_originalLv3 = false;
    }
    return HOOK_CONTINUE;
}

HookAction on_save_to_card_pre(ModContext*, void*, void*, void*) {
    if (g_forcing && g_originalLv3 && !dComIfGs_isTransformLV(kTransformLevel)) {
        set_transform_lv3(true);
        g_savePatched = true;
    }
    return HOOK_CONTINUE;
}

void on_save_to_card_post(ModContext*, void*, void*, void*) {
    if (g_savePatched) {
        g_savePatched = false;
        set_transform_lv3(false);
    }
}

void on_save_replaced(ModContext*, uint32_t, void*) {
    g_forcing = false;
    g_savePatched = false;
}

void keepWolfSwordVisible(ModContext*, void* args, void* retval, void*) {
    if (!g_wolfWeapons || retval == nullptr) {
        return;
    }

    auto* link = mods::arg<daAlink_c*>(args, 0);
    if (link != nullptr && link->checkWolf() && link->checkSwordGet() &&
        link->getSwordChangeWaitTimer() == 0 &&
        !link->checkNoResetFlg2(daPy_py_c::FLG2_UNK_2080000))
    {
        static bool logged = false;
        if (!logged) {
            logged = true;
            mods::log::info("Wolf Weapons: sword forced onto the wolf's back");
        }
        *static_cast<bool*>(retval) = true;
    }
}

void keepWolfShieldVisible(ModContext*, void* args, void* retval, void*) {
    if (!g_wolfWeapons || retval == nullptr) {
        return;
    }

    auto* link = mods::arg<daAlink_c*>(args, 0);
    if (link != nullptr && link->checkWolf() && link->checkShieldGet() &&
        link->getShieldChangeWaitTimer() == 0 &&
        !link->checkNoResetFlg2(daPy_py_c::FLG2_UNK_4080000))
    {
        *static_cast<bool*>(retval) = true;
    }
}

void forceSnowCode(ModContext*, void* args, void* retval, void*) {
    if (!g_leafForced || retval == nullptr) {
        return;
    }

    auto* link = mods::arg<const daAlink_c*>(args, 0);
    if (link != nullptr && link->checkBoardRide()) {
        *static_cast<bool*>(retval) = true;
    }
}

std::string trace_path() {
    return g_dataDir.empty() ? std::string() : g_dataDir + "/iceleaf_trace.txt";
}

std::string flag_path() {
    return g_dataDir.empty() ? std::string() : g_dataDir + "/iceleaf_attempt.flag";
}

template <typename... Args>
void ice_trace(const char* fmt, Args... args) {
    char text[256];
    std::snprintf(text, sizeof(text), fmt, args...);
    mods::log::info("Ice-Leafing trace: {}", text);
    const std::string path = trace_path();
    if (path.empty()) {
        return;
    }
    if (FILE* f = std::fopen(path.c_str(), "a")) {
        std::fprintf(f, "[%u] %s\n", g_frame, text);
        std::fclose(f);
    }
}

void guard_arm() {
    if (g_guardArmed) {
        return;
    }
    g_guardArmed = true;
    const std::string path = flag_path();
    if (!path.empty()) {
        if (FILE* f = std::fopen(path.c_str(), "w")) {
            std::fputs("attempt in progress\n", f);
            std::fclose(f);
        }
    }
}

void guard_disarm() {
    g_guardRelease = 0;
    if (!g_guardArmed) {
        return;
    }
    g_guardArmed = false;
    const std::string path = flag_path();
    if (!path.empty()) {
        std::remove(path.c_str());
    }
}

struct StartCheck {
    bool wolf;
    bool event;
    bool rideOn;
    bool restart;
    bool ground;
    bool alive;

    bool ok() const { return !wolf && !event && !rideOn && !restart && ground && alive; }

    unsigned bits() const {
        return (wolf ? 1u : 0u) | (event ? 2u : 0u) | (rideOn ? 4u : 0u) | (restart ? 8u : 0u) |
               (ground ? 16u : 0u) | (alive ? 32u : 0u);
    }
};

StartCheck check_start(daAlink_c* link) {
    StartCheck c;
    c.wolf = link->checkWolf() != 0;
    c.event = link->checkEventRun() != 0;
    c.rideOn = link->checkRideOn() != 0;
    c.restart = link->checkBoardRestart() != 0;
    c.ground = link->mLinkAcch.ChkGroundHit() != 0;
    c.alive = dComIfGs_getLife() > 0;
    return c;
}

void mount_ice_leaf(daAlink_c* link, fopAc_ac_c* leaf) {
    ice_trace("mount: setHeavyBoots");
    link->setHeavyBoots(0);
    if (link->mEquipItem != 0x103) {
        ice_trace("mount: deleteEquipItem");
        link->deleteEquipItem(TRUE, TRUE);
    } else {
        ice_trace("mount: offKandelaarModel");
        link->offKandelaarModel();
    }
    ice_trace("mount: freeGrabItem");
    link->freeGrabItem();

    ice_trace("mount: procBoardWaitInit");
    if (link->procBoardWaitInit(leaf)) {
        ice_trace("mount: setMode");
        static_cast<daObjIceLeaf_c*>(leaf)->setMode(daObjIceLeaf_c::MODE_PLAYER_WAIT_e);
        g_leafForced = true;
        g_leafRideFrames = 0;
        ice_trace("mount: done, riding");
    } else {
        ice_trace("mount: procBoardWaitInit refused, deleting leaf");
        fopAcM_delete(leaf);
        guard_disarm();
    }
}

void dismount_ice_leaf(daAlink_c* link) {
    guard_arm();
    ice_trace("dismount: setJumpMode");
    link->setJumpMode();
    ice_trace("dismount: procBackJumpInit");
    link->procBackJumpInit(0);

    fopAc_ac_c* leaf = link->mRideAcKeep.getActor();
    if (leaf != nullptr && fopAcM_GetName(leaf) == fpcNm_Obj_IceLeaf_e) {
        ice_trace("dismount: deleteActor");
        static_cast<daObjIceLeaf_c*>(leaf)->deleteActor();
    }
    ice_trace("dismount: clearData");
    link->mRideAcKeep.clearData();

    g_leafForced = false;
    g_guardRelease = kGuardReleaseFrames;
    ice_trace("dismount: done");
}

void update_ice_leaf() {
    ++g_frame;

    if (g_guardRelease > 0 && --g_guardRelease == 0) {
        guard_disarm();
    }

    if (!g_iceLeaf && !g_leafForced && g_leafId == fpcM_ERROR_PROCESS_ID_e) {
        if (g_guardRelease == 0) {
            guard_disarm();
        }
        return;
    }

    daAlink_c* link = daAlink_getAlinkActorClass();
    if (link == nullptr) {
        if (g_linkSeen) {
            ice_trace("Link actor is gone");
        }
        g_linkSeen = false;
        g_leafId = fpcM_ERROR_PROCESS_ID_e;
        g_leafWait = 0;
        g_leafAbandoned = false;
        g_leafForced = false;
        guard_disarm();
        return;
    }
    if (!g_linkSeen) {
        g_linkSeen = true;
        ice_trace("Link actor found");
    }

    const bool riding = link->checkBoardRide() != 0;

    if (g_iceLeaf && riding && !g_leafForced) {
        g_leafForced = true;
        g_leafRideFrames = 0;
        ice_trace("claimed a game-started ride");
    }

    if (g_leafForced) {
        if (riding) {
            if (++g_leafRideFrames == kLeafStableFrames) {
                ice_trace("ride is stable");
                guard_disarm();
            }
        } else {
            g_leafForced = false;
            g_leafCooldown = kLeafCooldown;
            ice_trace("ride ended after %d frames", g_leafRideFrames);
            if (g_leafRideFrames < kLeafQuickFrames) {
                ++g_leafQuickFails;
            } else {
                g_leafQuickFails = 0;
            }
            guard_disarm();

            if (g_iceLeaf && g_leafQuickFails >= kLeafMaxQuickFails) {
                g_leafQuickFails = 0;
                mods::log::warn("Ice-Leafing Mode: the Ice Leaf ride keeps ending right away, turning the option off");
                svc_config->set_int(mod_ctx, g_cvarIceLeaf, 0);
            }
        }
    }

    if (g_leafId != fpcM_ERROR_PROCESS_ID_e) {
        fopAc_ac_c* leaf = fopAcM_SearchByID(g_leafId);

        if (leaf == nullptr || fpcM_IsCreating(g_leafId)) {
            if (++g_leafWait > kLeafSpawnTimeout) {
                if (leaf == nullptr) {
                    g_leafId = fpcM_ERROR_PROCESS_ID_e;
                    g_leafWait = 0;
                    g_leafAbandoned = false;
                    g_leafCooldown = kLeafCooldown;
                    guard_disarm();
                    ice_trace("the leaf never appeared");
                } else if (!g_leafAbandoned) {
                    g_leafAbandoned = true;
                    ice_trace("the leaf is taking too long to load");
                }
            }
            return;
        }

        const bool abandoned = g_leafAbandoned;
        g_leafId = fpcM_ERROR_PROCESS_ID_e;
        g_leafWait = 0;
        g_leafAbandoned = false;

        const StartCheck c = check_start(link);
        if (!abandoned && g_iceLeaf && c.ok()) {
            ice_trace("leaf ready, mounting");
            mount_ice_leaf(link, leaf);
        } else {
            ice_trace("discarding leaf (abandoned=%d option=%d conditions=0x%x)", abandoned ? 1 : 0,
                g_iceLeaf ? 1 : 0, c.bits());
            fopAcM_delete(leaf);
            guard_disarm();
        }
        return;
    }

    if (!g_iceLeaf) {
        if (g_leafForced && riding && !link->checkWolf()) {
            dismount_ice_leaf(link);
        }
        g_leafForced = false;
        g_leafCooldown = 0;
        g_leafQuickFails = 0;
        g_haveStartCheck = false;
        return;
    }

    if (g_leafCooldown > 0) {
        --g_leafCooldown;
        return;
    }

    const StartCheck c = check_start(link);
    if (!g_haveStartCheck || c.bits() != g_lastStartBits) {
        g_haveStartCheck = true;
        g_lastStartBits = c.bits();
        ice_trace("start conditions changed: wolf=%d event=%d rideOn=%d restart=%d ground=%d alive=%d",
            c.wolf, c.event, c.rideOn, c.restart, c.ground, c.alive);
    }
    if (!c.ok()) {
        return;
    }

    guard_arm();
    ice_trace("fopAcM_create");
    g_leafId = fopAcM_create(fpcNm_Obj_IceLeaf_e, 0x1FFFF, &link->current.pos,
        fopAcM_GetRoomNo(link), &link->shape_angle, nullptr, -1);
    g_leafWait = 0;
    g_leafAbandoned = false;
    ice_trace("fopAcM_create returned id=%u", static_cast<unsigned>(g_leafId));

    if (g_leafId == fpcM_ERROR_PROCESS_ID_e) {
        g_leafCooldown = kLeafCooldown;
        guard_disarm();
        ice_trace("the game refused to create the leaf");
    }
}


bool model_is_hidden(daAlink_c* link, J3DModel* model) {
    if (model == nullptr) {
        return false;
    }
    if (model == link->mSwordModel || model == link->mSheathModel) {
        return g_invisible[INVIS_SWORD].hidden;
    }
    if (model == link->mShieldModel) {
        return g_invisible[INVIS_SHIELD].hidden;
    }
    if (model != link->mHeldItemModel && model != link->mpHookTipModel &&
        model != link->field_0x0710 && model != link->field_0x0714)
    {
        return false;
    }
    switch (link->mEquipItem) {
    case dItemNo_COPY_ROD_e:
    case dItemNo_COPY_ROD_2_e:
        return g_invisible[INVIS_DOMINION].hidden;
    case dItemNo_BOW_e:
        return g_invisible[INVIS_BOW].hidden;
    case dItemNo_IRONBALL_e:
        return g_invisible[INVIS_BALL_CHAIN].hidden;
    case dItemNo_HOOKSHOT_e:
    case dItemNo_W_HOOKSHOT_e:
        return g_invisible[INVIS_CLAWSHOT].hidden;
    case dItemNo_HORSE_FLUTE_e:
        return g_invisible[INVIS_HORSE_CALL].hidden;
    case dItemNo_BOOMERANG_e:
        return g_invisible[INVIS_BOOMERANG].hidden;
    default:
        return false;
    }
}

HookAction hide_link_model(ModContext*, void* args, void*, void*) {
    auto* link = mods::arg<daAlink_c*>(args, 0);
    if (link == nullptr) {
        return HOOK_CONTINUE;
    }
    return model_is_hidden(link, mods::arg<J3DModel*>(args, 1)) ? HOOK_SKIP_ORIGINAL :
                                                                  HOOK_CONTINUE;
}

HookAction hide_crod_draw(ModContext*, void*, void* retval, void*) {
    if (!g_invisible[INVIS_DOMINION].hidden) {
        return HOOK_CONTINUE;
    }
    if (retval != nullptr) {
        *static_cast<int*>(retval) = 1;
    }
    return HOOK_SKIP_ORIGINAL;
}

HookAction hide_spinner_draw(ModContext*, void*, void* retval, void*) {
    if (!g_invisible[INVIS_SPINNER].hidden) {
        return HOOK_CONTINUE;
    }
    if (retval != nullptr) {
        *static_cast<int*>(retval) = 1;
    }
    return HOOK_SKIP_ORIGINAL;
}

void on_invisible_changed(ModContext*, ConfigVarHandle, const ConfigVarValue* value,
    const ConfigVarValue*, void* user) {
    auto* item = static_cast<InvisibleItem*>(user);
    item->hidden = value != nullptr && value->int_value != 0;
    mods::log::info("Invisible Equipment: {} option changed to {}", item->label,
        item->hidden ? 1 : 0);
}

ModResult build_invisible_tab(ModContext*, UiWindowHandle, UiElementHandle left,
    UiElementHandle, void*, ModError*) {
    static const char* const kInvisibleOptions[] = {"False", "True"};
    for (InvisibleItem& item : g_invisible) {
        UiControlDesc control = UI_CONTROL_DESC_INIT;
        control.kind = UI_CONTROL_DROPDOWN;
        control.label = item.label;
        control.help_rml = item.help;
        control.binding = UI_BINDING_CONFIG_VAR;
        control.config_var = item.handle;
        control.options = kInvisibleOptions;
        control.option_count = 2;
        if (svc_ui->pane_add_control(mod_ctx, left, &control, nullptr) != MOD_OK) {
            mods::log::warn("failed to add the {} control", item.label);
        }
    }
    return MOD_OK;
}

void on_invisible_window_closed(ModContext*, UiWindowHandle, void*) {
    g_invisibleWindow = 0;
}

void on_open_invisible(ModContext*, void*) {
    if (g_invisibleWindow != 0) {
        return;
    }
    UiTabDesc tabs[1] = {UI_TAB_DESC_INIT};
    tabs[0].title = "Invisible Equipment";
    tabs[0].build = build_invisible_tab;
    UiWindowDesc desc = UI_WINDOW_DESC_INIT;
    desc.tabs = tabs;
    desc.tab_count = 1;
    desc.on_closed = on_invisible_window_closed;
    if (svc_ui->window_push(mod_ctx, &desc, &g_invisibleWindow) != MOD_OK) {
        mods::log::warn("failed to open the Invisible Equipment window");
    }
}

// --- Config  ------------------------------------------------------------------------------

void on_wolf_weapons_changed(ModContext*, ConfigVarHandle, const ConfigVarValue* value,
    const ConfigVarValue*, void*) {
    g_wolfWeapons = value != nullptr && value->int_value != 0;
    mods::log::info("Wolf Weapons option changed to {}", g_wolfWeapons ? 1 : 0);
    sync_transform_level();
}

void on_ice_leaf_changed(ModContext*, ConfigVarHandle, const ConfigVarValue* value,
    const ConfigVarValue*, void*) {
    g_iceLeaf = value != nullptr && value->int_value != 0;
    mods::log::info("Ice-Leafing Mode option changed to {}", g_iceLeaf ? 1 : 0);
}

ModResult build_panel(ModContext*, UiElementHandle panel, void*, ModError*) {
    svc_ui->pane_add_section(mod_ctx, panel, "Wolf Weapons");

    static const char* const kOptions[] = {"False", "True"};
    UiControlDesc control = UI_CONTROL_DESC_INIT;
    control.kind = UI_CONTROL_DROPDOWN;
    control.label = "Enabled";
    control.help_rml = kWolfWeaponsDescription;
    control.binding = UI_BINDING_CONFIG_VAR;
    control.config_var = g_cvarWolfWeapons;
    control.options = kOptions;
    control.option_count = 2;
    if (svc_ui->pane_add_control(mod_ctx, panel, &control, nullptr) != MOD_OK) {
        mods::log::warn("failed to add the Wolf Weapons control");
    }

    svc_ui->pane_add_text(mod_ctx, panel, kWolfWeaponsDescription, nullptr);

    svc_ui->pane_add_section(mod_ctx, panel, "[UNSTABLE] Ice-Leafing Mode");

    UiControlDesc iceControl = UI_CONTROL_DESC_INIT;
    iceControl.kind = UI_CONTROL_DROPDOWN;
    iceControl.label = "Enabled";
    iceControl.help_rml = kIceLeafDescription;
    iceControl.binding = UI_BINDING_CONFIG_VAR;
    iceControl.config_var = g_cvarIceLeaf;
    iceControl.options = kOptions;
    iceControl.option_count = 2;
    if (svc_ui->pane_add_control(mod_ctx, panel, &iceControl, nullptr) != MOD_OK) {
        mods::log::warn("failed to add the Ice-Leafing Mode control");
    }

    svc_ui->pane_add_text(mod_ctx, panel, kIceLeafDescription, nullptr);

    svc_ui->pane_add_section(mod_ctx, panel, "Invisible Equipment");

    UiControlDesc openControl = UI_CONTROL_DESC_INIT;
    openControl.kind = UI_CONTROL_BUTTON;
    openControl.label = "Open Menu";
    openControl.help_rml = kInvisibleDescription;
    openControl.on_pressed = on_open_invisible;
    if (svc_ui->pane_add_control(mod_ctx, panel, &openControl, nullptr) != MOD_OK) {
        mods::log::warn("failed to add the Invisible Equipment button");
    }

    svc_ui->pane_add_text(mod_ctx, panel, kInvisibleDescription, nullptr);
    return MOD_OK;
}

}

extern "C" {
MOD_EXPORT ModResult mod_initialize(ModError* error) {
    ConfigVarDesc cvarDesc = CONFIG_VAR_DESC_INIT;
    cvarDesc.name = "wolfWeapons";
    cvarDesc.type = CONFIG_VAR_INT;
    cvarDesc.default_int = 0;
    ModResult result = svc_config->register_var(mod_ctx, &cvarDesc, &g_cvarWolfWeapons);
    if (result != MOD_OK) {
        return mods::set_error(error, result, "failed to register wolfWeapons option");
    }

    int64_t value = 0;
    if (svc_config->get_int(mod_ctx, g_cvarWolfWeapons, &value) == MOD_OK) {
        g_wolfWeapons = value != 0;
    }
    result = svc_config->subscribe(mod_ctx, g_cvarWolfWeapons, on_wolf_weapons_changed, nullptr,
        nullptr);
    if (result != MOD_OK) {
        return mods::set_error(error, result, "failed to watch wolfWeapons option");
    }

    ConfigVarDesc iceDesc = CONFIG_VAR_DESC_INIT;
    iceDesc.name = "iceLeafingMode";
    iceDesc.type = CONFIG_VAR_INT;
    iceDesc.default_int = 0;
    result = svc_config->register_var(mod_ctx, &iceDesc, &g_cvarIceLeaf);
    if (result != MOD_OK) {
        return mods::set_error(error, result, "failed to register iceLeafingMode option");
    }

    int64_t iceValue = 0;
    if (svc_config->get_int(mod_ctx, g_cvarIceLeaf, &iceValue) == MOD_OK) {
        g_iceLeaf = iceValue != 0;
    }

    const char* dataDir = nullptr;
    if (svc_host->data_dir(mod_ctx, &dataDir) == MOD_OK && dataDir != nullptr) {
        g_dataDir = dataDir;
    } else {
        mods::log::warn("could not get the mod data directory; Ice-Leafing traces are log-only");
    }
    {
        const std::string flag = flag_path();
        FILE* f = flag.empty() ? nullptr : std::fopen(flag.c_str(), "r");
        if (f != nullptr) {
            std::fclose(f);
            std::remove(flag.c_str());
            if (g_iceLeaf) {
                g_iceLeaf = false;
                svc_config->set_int(mod_ctx, g_cvarIceLeaf, 0);
            }
            mods::log::warn("Ice-Leafing Mode: the previous attempt did not finish cleanly, option turned off");
            ice_trace("previous attempt did not finish cleanly, option reset to 0");
        }
    }
    result = svc_config->subscribe(mod_ctx, g_cvarIceLeaf, on_ice_leaf_changed, nullptr, nullptr);
    if (result != MOD_OK) {
        return mods::set_error(error, result, "failed to watch iceLeafingMode option");
    }

    for (InvisibleItem& item : g_invisible) {
        ConfigVarDesc itemDesc = CONFIG_VAR_DESC_INIT;
        itemDesc.name = item.name;
        itemDesc.type = CONFIG_VAR_INT;
        itemDesc.default_int = 0;
        result = svc_config->register_var(mod_ctx, &itemDesc, &item.handle);
        if (result != MOD_OK) {
            return mods::set_error(error, result, "failed to register an Invisible Equipment option");
        }
        int64_t itemValue = 0;
        if (svc_config->get_int(mod_ctx, item.handle, &itemValue) == MOD_OK) {
            item.hidden = itemValue != 0;
        }
        result = svc_config->subscribe(mod_ctx, item.handle, on_invisible_changed, &item, nullptr);
        if (result != MOD_OK) {
            return mods::set_error(error, result, "failed to watch an Invisible Equipment option");
        }
    }

    if (mods::hook::add_pre<LinkModelDraw>(svc_hook, hide_link_model) != MOD_OK) {
        mods::log::warn("could not hook Link's model drawing; Invisible Equipment will not work");
    }
    if (mods::hook::add_pre<CrodDraw>(svc_hook, hide_crod_draw) != MOD_OK) {
        mods::log::warn("could not hook the Dominion Rod ball; it will stay visible");
    }
    if (mods::hook::add_pre<SpinnerDraw>(svc_hook, hide_spinner_draw) != MOD_OK) {
        mods::log::warn("could not hook the Spinner; it will stay visible");
    }

    if (mods::hook::add_post<SnowCode>(svc_hook, forceSnowCode) != MOD_OK) {
        mods::log::warn("could not hook checkSnowCode; the Ice Leaf ride may end off snow");
    }

    result = mods::hook::add_post<WolfSwordDraw>(svc_hook, keepWolfSwordVisible);
    if (result != MOD_OK) {
        return mods::set_error(error, result, "failed sword visibility");
    }

    result = mods::hook::add_post<WolfShieldDraw>(svc_hook, keepWolfShieldVisible);
    if (result != MOD_OK) {
        return mods::set_error(error, result, "failed shield visibility");
    }

    if (mods::hook::add_pre<OnTransformLV>(svc_hook, on_transform_lv_on_pre) != MOD_OK) {
        mods::log::warn("could not hook onTransformLV; story progress while forced is not tracked");
    }
    if (mods::hook::add_pre<OffTransformLV>(svc_hook, on_transform_lv_off_pre) != MOD_OK) {
        mods::log::warn("could not hook offTransformLV; forced level may be cleared by the game");
    }
    if (mods::hook::add_pre<SaveToCard>(svc_hook, on_save_to_card_pre) != MOD_OK ||
        mods::hook::add_post<SaveToCard>(svc_hook, on_save_to_card_post) != MOD_OK)
    {
        mods::log::warn("could not hook save writing; a save made while forced keeps Level 3");
    }

    if (svc_save != nullptr) {
        if (svc_save->observe_saves(mod_ctx, on_save_replaced, on_save_replaced, nullptr, nullptr,
                nullptr) != MOD_OK)
        {
            mods::log::warn("could not observe save events");
        }
    }

    UiModsPanelDesc panel = UI_MODS_PANEL_DESC_INIT;
    panel.build = build_panel;
    result = svc_ui->register_mods_panel(mod_ctx, &panel);
    if (result != MOD_OK) {
        return mods::set_error(error, result, "failed to register mod panel");
    }

    mods::log::info("geotweaks initialized (Wolf Weapons option = {}, Ice-Leafing Mode option = {})",
        g_wolfWeapons ? 1 : 0, g_iceLeaf ? 1 : 0);
    return MOD_OK;
}

MOD_EXPORT ModResult mod_update(ModError*) {
    sync_transform_level();
    update_ice_leaf();
    return MOD_OK;
}

MOD_EXPORT ModResult mod_shutdown(ModError*) {
    g_wolfWeapons = false;
    sync_transform_level();
    g_iceLeaf = false;
    update_ice_leaf();
    guard_disarm();
    g_forcing = false;
    g_savePatched = false;
    g_cvarWolfWeapons = 0;
    g_cvarIceLeaf = 0;
    for (InvisibleItem& item : g_invisible) {
        item.hidden = false;
        item.handle = 0;
    }
    return MOD_OK;
}
}

#include "mods/service.hpp"
#include "mods/svc/config.h"
#include "mods/svc/hook.hpp"
#include "mods/svc/log.hpp"
#include "mods/svc/save.h"
#include "mods/svc/ui.h"

// Game includes
#include "d/actor/d_a_alink.h"
#include "d/d_com_inf_game.h"
#include "d/d_save.h"

DEFINE_MOD();

IMPORT_SERVICE(LogService, svc_log);
IMPORT_SERVICE(HookService, svc_hook);
IMPORT_SERVICE(ConfigService, svc_config);
IMPORT_SERVICE(UiService, svc_ui);
IMPORT_OPTIONAL_SERVICE(SaveService, svc_save);

// Hook targets (declared at global scope, like the SDK examples).
//
// daAlink_c::setWolfItemMatrix()
// only wolf specific visibility gate
// atleast i think so
DEFINE_HOOK_SYMBOL("daAlink_c::checkSwordDraw", bool(daAlink_c*), WolfSwordDraw);
DEFINE_HOOK_SYMBOL("daAlink_c::checkShieldDraw", bool(daAlink_c*), WolfShieldDraw);

// The game itself may turn Transform Level 3 on (reaching it in the story) or off (debug menu)
// while we are forcing; these let us follow that.
DEFINE_HOOK(&dSv_player_status_b_c::onTransformLV, OnTransformLV);
DEFINE_HOOK(&dSv_player_status_b_c::offTransformLV, OffTransformLV);

// Used to keep the forced bit out of save files.
DEFINE_HOOK(&dSv_info_c::memory_to_card, SaveToCard);

// ---------------------------------------------------------------------------------------------
// Wolf Weapons
//
// Forces Wolf form to have the sword/shield on its back (like the Ordon-as-Wolf segment), and
// forces Transform Level 3 so Midna is not riding on the back. Turning the option off puts the
// player's transform level back to whatever it was before.
// ---------------------------------------------------------------------------------------------

namespace {

// Bit index in dSv_player_status_b_c::mTransformLevelFlag. daMidna_c::checkMidnaRealBody() reads
// this bit; with it set Midna is in her real body instead of riding on Wolf Link's back.
constexpr int kTransformLevel = 3;

constexpr const char* kWolfWeaponsDescription =
    "Forces Wolf form to have weapons on the model's back just like the Ordon as Wolf segment. "
    "Also forces Transform Level 3 (Midna is not on back)";

ConfigVarHandle g_cvarWolfWeapons = 0;

bool g_wolfWeapons = false;  // current option value (0 = off, 1 = on)
bool g_forcing = false;      // we have forced Transform Level 3 on and still owe a restore
bool g_originalLv3 = false;  // was Transform Level 3 set before we forced it?
bool g_selfWrite = false;    // true while this mod itself is flipping the bit
bool g_savePatched = false;  // true between the pre/post hook of a save write

// --- Transform Level 3 ------------------------------------------------------------------------

void set_transform_lv3(bool on) {
    g_selfWrite = true;
    if (on) {
        dComIfGs_onTransformLV(kTransformLevel);
    } else {
        dComIfGs_offTransformLV(kTransformLevel);
    }
    g_selfWrite = false;
}

// Brings the save's Transform Level 3 bit in line with the option. Cheap, called every frame.
void sync_transform_level() {
    if (g_wolfWeapons) {
        // Wait for a loaded game so the "original" value is the real save's, not title defaults.
        if (dComIfGp_getLinkPlayer() == nullptr) {
            return;
        }
        if (!g_forcing) {
            g_originalLv3 = dComIfGs_isTransformLV(kTransformLevel) != 0;
            g_forcing = true;
        }
        if (!dComIfGs_isTransformLV(kTransformLevel)) {
            set_transform_lv3(true);
        }
    } else if (g_forcing) {
        g_forcing = false;
        if (!g_originalLv3 && dComIfGs_isTransformLV(kTransformLevel)) {
            set_transform_lv3(false);
        }
    }
}

// Follow the game's own changes to the bit so disabling the option never undoes real progress.
HookAction on_transform_lv_on_pre(ModContext*, void* args, void*, void*) {
    if (g_forcing && !g_selfWrite && mods::arg<int>(args, 1) == kTransformLevel) {
        g_originalLv3 = true;
    }
    return HOOK_CONTINUE;
}

HookAction on_transform_lv_off_pre(ModContext*, void* args, void*, void*) {
    if (g_forcing && !g_selfWrite && mods::arg<int>(args, 1) == kTransformLevel) {
        // Keep the forced bit; just remember that the "real" value is now off.
        g_originalLv3 = false;
        return HOOK_SKIP_ORIGINAL;
    }
    return HOOK_CONTINUE;
}

// Never write the forced bit into a save file: show the original value while it is serialized.
HookAction on_save_to_card_pre(ModContext*, void*, void*, void*) {
    if (g_forcing && !g_originalLv3 && dComIfGs_isTransformLV(kTransformLevel)) {
        set_transform_lv3(false);
        g_savePatched = true;
    }
    return HOOK_CONTINUE;
}

void on_save_to_card_post(ModContext*, void*, void*, void*) {
    if (g_savePatched) {
        g_savePatched = false;
        set_transform_lv3(true);
    }
}

// A different save was loaded or created: the old "original" value no longer applies, so start
// tracking again from the new data on the next frame (nothing to restore, the data was replaced).
void on_save_replaced(ModContext*, uint32_t, void*) {
    g_forcing = false;
    g_savePatched = false;
}

// --- Weapons on the wolf's back ---------------------------------------------------------------

void keepWolfSwordVisible(ModContext*, void* args, void* retval, void*) {
    if (!g_wolfWeapons || retval == nullptr) {
        return;
    }

    auto* link = mods::arg<daAlink_c*>(args, 0);
    if (link != nullptr && link->checkWolf() && link->checkSwordGet() &&
        link->getSwordChangeWaitTimer() == 0 &&
        !link->checkNoResetFlg2(daPy_py_c::FLG2_UNK_2080000))
    {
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

// --- Config + UI ------------------------------------------------------------------------------

void on_wolf_weapons_changed(ModContext*, ConfigVarHandle, const ConfigVarValue* value,
    const ConfigVarValue*, void*) {
    g_wolfWeapons = value != nullptr && value->int_value != 0;
    sync_transform_level();
}

ModResult build_panel(ModContext*, UiElementHandle panel, void*, ModError*) {
    svc_ui->pane_add_section(mod_ctx, panel, "Wolf Weapons");

    // "0" = off, "1" = on. The dropdown value is the option index.
    static const char* const kOptions[] = {"0", "1"};
    UiControlDesc control = UI_CONTROL_DESC_INIT;
    control.kind = UI_CONTROL_DROPDOWN;
    control.label = "Wolf Weapons";
    control.help_rml = kWolfWeaponsDescription;
    control.binding = UI_BINDING_CONFIG_VAR;
    control.config_var = g_cvarWolfWeapons;
    control.options = kOptions;
    control.option_count = 2;
    if (svc_ui->pane_add_control(mod_ctx, panel, &control, nullptr) != MOD_OK) {
        mods::log::warn("failed to add the Wolf Weapons control");
    }

    // Mod panels have no help pane, so show the description inline as well.
    svc_ui->pane_add_text(mod_ctx, panel, kWolfWeaponsDescription, nullptr);
    return MOD_OK;
}

}  // namespace

extern "C" {
MOD_EXPORT ModResult mod_initialize(ModError* error) {
    // Config option: 0 = off (default), 1 = on.
    ConfigVarDesc cvarDesc = CONFIG_VAR_DESC_INIT;
    cvarDesc.name = "wolfWeapons";
    cvarDesc.type = CONFIG_VAR_INT;
    cvarDesc.default_int = 0;
    ModResult result = svc_config->register_var(mod_ctx, &cvarDesc, &g_cvarWolfWeapons);
    if (result != MOD_OK) {
        return mods::set_error(error, result, "failed to register wolfWeapons option");
    }

    // Values loaded from config.json at registration do not fire callbacks, so read it now.
    int64_t value = 0;
    if (svc_config->get_int(mod_ctx, g_cvarWolfWeapons, &value) == MOD_OK) {
        g_wolfWeapons = value != 0;
    }
    result = svc_config->subscribe(mod_ctx, g_cvarWolfWeapons, on_wolf_weapons_changed, nullptr,
        nullptr);
    if (result != MOD_OK) {
        return mods::set_error(error, result, "failed to watch wolfWeapons option");
    }

    // Weapons on the wolf's back.
    result = mods::hook::add_post<WolfSwordDraw>(svc_hook, keepWolfSwordVisible);
    if (result != MOD_OK) {
        return mods::set_error(error, result, "failed sword visibility");
    }

    result = mods::hook::add_post<WolfShieldDraw>(svc_hook, keepWolfShieldVisible);
    if (result != MOD_OK) {
        return mods::set_error(error, result, "failed shield visibility");
    }

    // Transform Level bookkeeping. These only protect edge cases (story progress while forced,
    // saving while forced), so a failure is logged instead of disabling the mod.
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

    mods::log::info("geotweaks initialized");
    return MOD_OK;
}

MOD_EXPORT ModResult mod_update(ModError*) {
    sync_transform_level();
    return MOD_OK;
}

MOD_EXPORT ModResult mod_shutdown(ModError*) {
    // Give the player their original transform level back before the mod goes away.
    g_wolfWeapons = false;
    sync_transform_level();
    g_forcing = false;
    g_savePatched = false;
    g_cvarWolfWeapons = 0;
    return MOD_OK;
}
}

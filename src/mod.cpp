#include "mods/service.hpp"
#include "mods/svc/config.h"
#include "mods/svc/hook.hpp"
#include "mods/svc/log.hpp"
#include "mods/svc/save.h"
#include "mods/svc/ui.h"

#include "d/actor/d_a_alink.h"
#include "d/actor/d_a_arrow.h"
#include "d/actor/d_a_crod.h"
#include "d/actor/d_a_spinner.h"
#include "d/d_com_inf_game.h"
#include "d/d_kankyo.h"
#include "d/d_save.h"

DEFINE_MOD();

IMPORT_SERVICE(LogService, svc_log);
IMPORT_SERVICE(HookService, svc_hook);
IMPORT_SERVICE(ConfigService, svc_config);
IMPORT_SERVICE(UiService, svc_ui);
IMPORT_OPTIONAL_SERVICE(SaveService, svc_save);

// Hook targets
DEFINE_HOOK_SYMBOL("daAlink_c::checkSwordDraw", bool(daAlink_c*), WolfSwordDraw);
DEFINE_HOOK_SYMBOL("daAlink_c::checkShieldDraw", bool(daAlink_c*), WolfShieldDraw);
DEFINE_HOOK_SYMBOL("daAlink_c::execute", int(daAlink_c*), AlinkExecute);
DEFINE_HOOK_SYMBOL("daAlink_c::swordUnequip", void(daAlink_c*), SwordUnequip);

DEFINE_HOOK(&dSv_player_status_b_c::onTransformLV, OnTransformLV);
DEFINE_HOOK(&dSv_player_status_b_c::offTransformLV, OffTransformLV);

DEFINE_HOOK(&dSv_info_c::memory_to_card, SaveToCard);

DEFINE_HOOK(&daAlink_c::modelDraw, LinkModelDraw);
DEFINE_HOOK(&daCrod_c::draw, CrodDraw);
DEFINE_HOOK(&daSpinner_c::draw, SpinnerDraw);
DEFINE_HOOK(&daArrow_c::draw, ArrowDraw);

namespace {
constexpr int kTransformLevel = 3;

// --- Setting Descriptions  ------------------------------------------------------------------------------

constexpr const char* kWolfWeaponsDescription =
    "Forces Wolf form to have weapons on the model's back just like the Ordon as Wolf segment. "
    "Also forces Transform Level 3 (Midna is not on back.) Charge attack will be unavailable. Neither will opening doors as Wolf nor tackling Ganon.";

constexpr const char* kInvisibleDescription =
    "Makes equipment not visible on the client, may be useful for specific player models. Casted shadows may still show the item visible.";

static const char* const kBasicOptions[] = {"False", "True"};
static const char* const kSwordFlourishOptions[] = {
    "Don't Override", "Always Flourish", "Never Flourish"};
static const char* const kWeatherOptions[] = {
    "Don't Override", "Clear", "Rain", "Thunderstorm"};
static const char* const kCloudOptions[] = {
    "Don't Override (Normal Clouds)", "Disable Clouds Entirely", "Cloudy"};
static const char* const kDominionRodOptions[] = {
    "False", "True", "True (Rod Only)", "True (Energy-Ball Only)"};
static const char* const kBowOptions[] = {
    "False", "True", "True (Bow Only)", "True (Arrows Only)"};

enum HideMode {
    HIDE_OFF = 0,
    HIDE_ALL = 1,
    HIDE_PART_A = 2,
    HIDE_PART_B = 3,
};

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
    INVIS_SWORD,
    INVIS_SHIELD,
    INVIS_DOMINION,
    INVIS_BOW,
    INVIS_BALL_CHAIN,
    INVIS_CLAWSHOT,
    INVIS_HORSE_CALL,
    INVIS_SPINNER,
    INVIS_SLINGSHOT,
    INVIS_BOTTLES,
    INVIS_IRON_BOOTS,
    INVIS_COUNT
};

InvisibleItem g_invisible[INVIS_COUNT] = {
    {"invisibleSword", "Sword", "Hides any sword and its sheath. But not in the Equipment screen. Light Sword particles still render.",
        kBasicOptions, 2, 0, HIDE_OFF},
    {"invisibleShield", "Shield", "Hides any shield. But not in the Equipment screen.", kBasicOptions, 2, 0, HIDE_OFF},
    {"invisibleDominionRod", "Dominion Rod",
        "Hides the Dominion Rod (unpowered and powered). True (Rod Only) hides just the rod, True (Energy-Ball Only) hides just the energy ball it throws.",
        kDominionRodOptions, 4, 0, HIDE_OFF},
    {"invisibleBow", "Hero's Bow",
        "Hides the Hero's Bow.",
        kBowOptions, 4, 0, HIDE_OFF},
    {"invisibleBallAndChain", "Ball and Chain",
        "Hides the Ball and Chain. The chain itself is still drawn.", kBasicOptions, 2, 0,
        HIDE_OFF},
    {"invisibleClawshot", "Clawshot(s)",
        "Hides the Clawshot and the Double Clawshots. The chain itself is still drawn.",
        kBasicOptions, 2, 0, HIDE_OFF},
    {"invisibleHorseCall", "Horse Call", "Hides the Horse Call.", kBasicOptions, 2, 0, HIDE_OFF},
    {"invisibleSpinner", "Spinner", "Hides the Spinner.", kBasicOptions, 2, 0, HIDE_OFF},
    {"invisibleSlingshot", "Slingshot", "Hides the Slingshot.", kBasicOptions, 2, 0, HIDE_OFF},
    {"invisibleBottles", "Bottles", "Hides bottles and its contents.", kBasicOptions, 2, 0,
        HIDE_OFF},
    {"invisibleIronBoots", "Iron Boots", "Hides the Iron Boots.", kBasicOptions, 2, 0,
        HIDE_OFF},
};

UiWindowHandle g_configWindow = 0;

ConfigVarHandle g_cvarWolfWeapons = 0;
ConfigVarHandle g_cvarSwordFlourish = 0;
ConfigVarHandle g_cvarWeather = 0;
ConfigVarHandle g_cvarClouds = 0;

bool g_wolfWeapons = false;
int g_swordFlourish = 0;
int g_weather = 0;
int g_clouds = 0;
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

void apply_sword_flourish(ModContext*, void* args, void*, void*) {
    if (g_swordFlourish == 0) {
        return;
    }

    auto* link = mods::arg<daAlink_c*>(args, 0);
    if (link == nullptr) {
        return;
    }

    if (g_swordFlourish == 2) {
        link->mSwordFlourishTimer = 0;
    }
}

void force_sword_flourish_on_sheath(ModContext*, void* args, void*, void*) {
    if (g_swordFlourish != 1) {
        return;
    }
    auto* link = mods::arg<daAlink_c*>(args, 0);
    if (link != nullptr && link->mEquipItem == 0x103) {
        link->mSwordFlourishTimer = 30;
    }
}

bool model_is_hidden(daAlink_c* link, J3DModel* model) {
    if (model == nullptr) {
        return false;
    }
    if (model == link->mSwordModel || model == link->mSheathModel) {
        return g_invisible[INVIS_SWORD].mode != HIDE_OFF;
    }
    if (model == link->mShieldModel) {
        return g_invisible[INVIS_SHIELD].mode != HIDE_OFF;
    }
    if (model == link->mpLinkBootModels[0] || model == link->mpLinkBootModels[1]) {
        return g_invisible[INVIS_IRON_BOOTS].mode != HIDE_OFF;
    }
    if (model != link->mHeldItemModel && model != link->mpHookTipModel &&
        model != link->field_0x0710 && model != link->field_0x0714)
    {
        return false;
    }
    if (daAlink_c::checkBottleItem(link->mEquipItem)) {
        return g_invisible[INVIS_BOTTLES].mode != HIDE_OFF;
    }
    switch (link->mEquipItem) {
    case dItemNo_COPY_ROD_e:
    case dItemNo_COPY_ROD_2_e: {
        const int mode = g_invisible[INVIS_DOMINION].mode;
        return mode == HIDE_ALL || mode == HIDE_PART_A;
    }
    case dItemNo_BOW_e: {
        const int mode = g_invisible[INVIS_BOW].mode;
        return mode == HIDE_ALL || mode == HIDE_PART_A;
    }
    case dItemNo_PACHINKO_e:
        return g_invisible[INVIS_SLINGSHOT].mode != HIDE_OFF;
    case dItemNo_IRONBALL_e:
        return g_invisible[INVIS_BALL_CHAIN].mode != HIDE_OFF;
    case dItemNo_HOOKSHOT_e:
    case dItemNo_W_HOOKSHOT_e:
        return g_invisible[INVIS_CLAWSHOT].mode != HIDE_OFF;
    case dItemNo_HORSE_FLUTE_e:
        return g_invisible[INVIS_HORSE_CALL].mode != HIDE_OFF;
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
    const int mode = g_invisible[INVIS_DOMINION].mode;
    if (mode != HIDE_ALL && mode != HIDE_PART_B) {
        return HOOK_CONTINUE;
    }
    if (retval != nullptr) {
        *static_cast<int*>(retval) = 1;
    }
    return HOOK_SKIP_ORIGINAL;
}

HookAction hide_spinner_draw(ModContext*, void*, void* retval, void*) {
    if (g_invisible[INVIS_SPINNER].mode == HIDE_OFF) {
        return HOOK_CONTINUE;
    }
    if (retval != nullptr) {
        *static_cast<int*>(retval) = 1;
    }
    return HOOK_SKIP_ORIGINAL;
}

HookAction hide_arrow_draw(ModContext*, void*, void* retval, void*) {
    const int mode = g_invisible[INVIS_BOW].mode;
    if (mode != HIDE_ALL && mode != HIDE_PART_B) {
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
    item->mode = value != nullptr ? static_cast<int>(value->int_value) : HIDE_OFF;
    mods::log::info("Invisible Equipment: {} option changed to {}", item->label, item->mode);
}

ModResult build_invisible_tab(ModContext*, UiWindowHandle, UiElementHandle left,
    UiElementHandle, void*, ModError*) {
    for (InvisibleItem& item : g_invisible) {
        UiControlDesc control = UI_CONTROL_DESC_INIT;
        control.kind = UI_CONTROL_DROPDOWN;
        control.label = item.label;
        control.help_rml = item.help;
        control.binding = UI_BINDING_CONFIG_VAR;
        control.config_var = item.handle;
        control.options = item.options;
        control.option_count = item.option_count;
        if (svc_ui->pane_add_control(mod_ctx, left, &control, nullptr) != MOD_OK) {
            mods::log::warn("failed to add the {} control", item.label);
        }
    }
    return MOD_OK;
}

void on_config_window_closed(ModContext*, UiWindowHandle, void*) {
    g_configWindow = 0;
}
// --- Config  ------------------------------------------------------------------------------
ModResult build_models_page(ModContext*, UiWindowHandle, UiElementHandle left, UiElementHandle right,
    void*, ModError*) {
    svc_ui->pane_add_section(mod_ctx, left, "Wolf Weapons");
    UiControlDesc control = UI_CONTROL_DESC_INIT;
    control.kind = UI_CONTROL_DROPDOWN;
    control.label = "Enabled";
    control.help_rml = kWolfWeaponsDescription;
    control.binding = UI_BINDING_CONFIG_VAR;
    control.config_var = g_cvarWolfWeapons;
    control.options = kBasicOptions;
    control.option_count = 2;
    svc_ui->pane_add_control(mod_ctx, left, &control, nullptr);
    svc_ui->pane_add_section(mod_ctx, left, "Invisible Equipment");
    return build_invisible_tab(mod_ctx, 0, left, right, nullptr, nullptr);
}

ModResult build_gameplay_page(ModContext*, UiWindowHandle, UiElementHandle left, UiElementHandle,
    void*, ModError*) {
    svc_ui->pane_add_section(mod_ctx, left, "Sword Flourish Behavior");
    UiControlDesc control = UI_CONTROL_DESC_INIT;
    control.kind = UI_CONTROL_DROPDOWN;
    control.label = "Behavior";
    control.help_rml = "Customize the behavior of sword flourishes.";
    control.binding = UI_BINDING_CONFIG_VAR;
    control.config_var = g_cvarSwordFlourish;
    control.options = kSwordFlourishOptions;
    control.option_count = 3;
    return svc_ui->pane_add_control(mod_ctx, left, &control, nullptr);
}

ModResult build_scene_page(ModContext*, UiWindowHandle, UiElementHandle left, UiElementHandle,
    void*, ModError*) {
    svc_ui->pane_add_section(mod_ctx, left, "Scene Editor");
    UiControlDesc control = UI_CONTROL_DESC_INIT;
    control.kind = UI_CONTROL_DROPDOWN;
    control.label = "Weather";
    control.help_rml = "Tweak the weather. Persists between loading zones and restarts. Never ends unless changed. (!WARNING! : Rain/Thunder can still occur indoors, frequently crashing the game.)";
    control.binding = UI_BINDING_CONFIG_VAR;
    control.config_var = g_cvarWeather;
    control.options = kWeatherOptions;
    control.option_count = 4;
    ModResult result = svc_ui->pane_add_control(mod_ctx, left, &control, nullptr);
    if (result != MOD_OK) {
        return result;
    }

    UiControlDesc clouds = UI_CONTROL_DESC_INIT;
    clouds.kind = UI_CONTROL_DROPDOWN;
    clouds.label = "Clouds";
    clouds.help_rml = "Customize the sky clouds independently of the weather setting.";
    clouds.binding = UI_BINDING_CONFIG_VAR;
    clouds.config_var = g_cvarClouds;
    clouds.options = kCloudOptions;
    clouds.option_count = 3;
    return svc_ui->pane_add_control(mod_ctx, left, &clouds, nullptr);
}

void on_open_config(ModContext*, void*) {
    if (g_configWindow != 0) {
        return;
    }
    UiTabDesc tabs[3] = {UI_TAB_DESC_INIT, UI_TAB_DESC_INIT, UI_TAB_DESC_INIT};
    tabs[0].title = "Models";
    tabs[0].build = build_models_page;
    tabs[1].title = "Gameplay";
    tabs[1].build = build_gameplay_page;
    tabs[2].title = "Scene";
    tabs[2].build = build_scene_page;
    UiWindowDesc desc = UI_WINDOW_DESC_INIT;
    desc.tabs = tabs;
    desc.tab_count = 3;
    desc.on_closed = on_config_window_closed;
    if (svc_ui->window_push(mod_ctx, &desc, &g_configWindow) != MOD_OK) {
        mods::log::warn("failed to open the Configure window");
    }
}

void on_wolf_weapons_changed(ModContext*, ConfigVarHandle, const ConfigVarValue* value,
    const ConfigVarValue*, void*) {
    g_wolfWeapons = value != nullptr && value->int_value != 0;
    mods::log::info("Wolf Weapons option changed to {}", g_wolfWeapons ? 1 : 0);
    sync_transform_level();
}

void on_sword_flourish_changed(ModContext*, ConfigVarHandle, const ConfigVarValue* value,
    const ConfigVarValue*, void*) {
    g_swordFlourish = value != nullptr ? static_cast<int>(value->int_value) : 0;
}

void on_weather_changed(ModContext*, ConfigVarHandle, const ConfigVarValue* value,
    const ConfigVarValue*, void*) {
    g_weather = value != nullptr ? static_cast<int>(value->int_value) : 0;
}

void on_clouds_changed(ModContext*, ConfigVarHandle, const ConfigVarValue* value,
    const ConfigVarValue*, void*) {
    g_clouds = value != nullptr ? static_cast<int>(value->int_value) : 0;
}

ModResult build_panel(ModContext*, UiElementHandle panel, void*, ModError*) {
    svc_ui->pane_add_section(mod_ctx, panel, "Mod Configurations");
    UiControlDesc openControl = UI_CONTROL_DESC_INIT;
    openControl.kind = UI_CONTROL_BUTTON;
    openControl.label = "Configure...";
    openControl.help_rml = "No Description, shouldnt be visible anyway.";
    openControl.on_pressed = on_open_config;
    if (svc_ui->pane_add_control(mod_ctx, panel, &openControl, nullptr) != MOD_OK) {
        mods::log::warn("failed to add the Configure button");
    }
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

    ConfigVarDesc flourishDesc = CONFIG_VAR_DESC_INIT;
    flourishDesc.name = "swordFlourishBehavior";
    flourishDesc.type = CONFIG_VAR_INT;
    flourishDesc.default_int = 0;
    result = svc_config->register_var(mod_ctx, &flourishDesc, &g_cvarSwordFlourish);
    if (result != MOD_OK) {
        return mods::set_error(error, result, "failed to register swordFlourishBehavior option");
    }
    int64_t flourishValue = 0;
    if (svc_config->get_int(mod_ctx, g_cvarSwordFlourish, &flourishValue) == MOD_OK) {
        g_swordFlourish = static_cast<int>(flourishValue);
    }
    result = svc_config->subscribe(mod_ctx, g_cvarSwordFlourish, on_sword_flourish_changed,
        nullptr, nullptr);
    if (result != MOD_OK) {
        return mods::set_error(error, result, "failed to watch swordFlourishBehavior option");
    }

    ConfigVarDesc weatherDesc = CONFIG_VAR_DESC_INIT;
    weatherDesc.name = "weather";
    weatherDesc.type = CONFIG_VAR_INT;
    weatherDesc.default_int = 0;
    result = svc_config->register_var(mod_ctx, &weatherDesc, &g_cvarWeather);
    if (result != MOD_OK) {
        return mods::set_error(error, result, "failed to register weather option");
    }
    int64_t weatherValue = 0;
    if (svc_config->get_int(mod_ctx, g_cvarWeather, &weatherValue) == MOD_OK) {
        g_weather = static_cast<int>(weatherValue);
    }
    result = svc_config->subscribe(mod_ctx, g_cvarWeather, on_weather_changed, nullptr, nullptr);
    if (result != MOD_OK) {
        return mods::set_error(error, result, "failed to watch weather option");
    }

    ConfigVarDesc cloudsDesc = CONFIG_VAR_DESC_INIT;
    cloudsDesc.name = "clouds";
    cloudsDesc.type = CONFIG_VAR_INT;
    cloudsDesc.default_int = 0;
    result = svc_config->register_var(mod_ctx, &cloudsDesc, &g_cvarClouds);
    if (result != MOD_OK) {
        return mods::set_error(error, result, "failed to register clouds option");
    }
    int64_t cloudsValue = 0;
    if (svc_config->get_int(mod_ctx, g_cvarClouds, &cloudsValue) == MOD_OK) {
        g_clouds = static_cast<int>(cloudsValue);
    }
    result = svc_config->subscribe(mod_ctx, g_cvarClouds, on_clouds_changed, nullptr, nullptr);
    if (result != MOD_OK) {
        return mods::set_error(error, result, "failed to watch clouds option");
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
            item.mode = static_cast<int>(itemValue);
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
    if (mods::hook::add_pre<ArrowDraw>(svc_hook, hide_arrow_draw) != MOD_OK) {
        mods::log::warn("could not hook fired arrows; they will stay visible");
    }
    result = mods::hook::add_post<WolfSwordDraw>(svc_hook, keepWolfSwordVisible);
    if (result != MOD_OK) {
        return mods::set_error(error, result, "failed sword visibility");
    }
    result = mods::hook::add_post<WolfShieldDraw>(svc_hook, keepWolfShieldVisible);
    if (result != MOD_OK) {
        return mods::set_error(error, result, "failed shield visibility");
    }

    result = mods::hook::add_post<AlinkExecute>(svc_hook, apply_sword_flourish);
    if (result != MOD_OK) {
        return mods::set_error(error, result, "failed sword flourish behavior");
    }
    result = mods::hook::add_post<SwordUnequip>(svc_hook, force_sword_flourish_on_sheath);
    if (result != MOD_OK) {
        return mods::set_error(error, result, "failed sword flourish on sheath");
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

    mods::log::info("RixsAlterations initialized", g_wolfWeapons ? 1 : 0);
    return MOD_OK;
}

MOD_EXPORT ModResult mod_update(ModError*) {
    sync_transform_level();
    if (g_weather == 1) {
        dKyw_rain_set(0);
        dKy_getEnvlight()->mThunderEff.mMode = 0;
    } else if (g_weather == 2) {
        dKyw_rain_set(125);
        dKy_getEnvlight()->mThunderEff.mMode = 0;
    } else if (g_weather == 3) {
        dKyw_rain_set(250);
        dKy_getEnvlight()->mThunderEff.mMode = 1;
    }
    if (g_clouds == 1) {
        dKy_getEnvlight()->mMoyaCount = 0;
    } else if (g_clouds == 2) {
        dKy_getEnvlight()->mMoyaMode = 7;
        dKy_getEnvlight()->mMoyaCount = 49;
    }
    return MOD_OK;
}

MOD_EXPORT ModResult mod_shutdown(ModError*) {
    g_wolfWeapons = false;
    sync_transform_level();
    g_forcing = false;
    g_savePatched = false;
    g_cvarWolfWeapons = 0;
    g_cvarSwordFlourish = 0;
    g_cvarWeather = 0;
    g_cvarClouds = 0;
    g_swordFlourish = 0;
    g_weather = 0;
    g_clouds = 0;
    for (InvisibleItem& item : g_invisible) {
        item.mode = HIDE_OFF;
        item.handle = 0;
    }
    return MOD_OK;
}
}

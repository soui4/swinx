#include "keyboard.h"
#include "SConnection.h"
#include "debug.h"
#include <algorithm>
#define kLogTag "keyboard"

#define qWarning  WARN
#define qWarning0 WARN

struct KeyMap
{
    xcb_keysym_t keysym;
    uint32_t vk;
};

static int KeyMapComp(const void *p1, const void *p2)
{
    const KeyMap *km1 = (const KeyMap *)p1;
    const KeyMap *km2 = (const KeyMap *)p2;
    return (int)km1->keysym - (int)km2->keysym;
}

// keyboard mapping table
static KeyMap KeyTbl[] = {

    // misc keys

    XK_Escape, VK_ESCAPE, XK_Tab, VK_TAB,
    // XK_ISO_Left_Tab,            Qt::Key_Backtab,
    XK_BackSpace, VK_BACK, XK_Return, VK_RETURN, XK_Insert, VK_INSERT, XK_Delete, VK_DELETE, XK_Clear, VK_DELETE, XK_Pause, VK_PAUSE, XK_Print, VK_PRINT,
    //    0x1005FF60,                 Qt::Key_SysReq,         // hardcoded Sun SysReq
    //    0x1007ff00,                 Qt::Key_SysReq,         // hardcoded X386 SysReq

    // cursor movement

    XK_Home, VK_HOME, XK_End, VK_END, XK_Left, VK_LEFT, XK_Up, VK_UP, XK_Right, VK_RIGHT, XK_Down, VK_DOWN, XK_Prior, VK_PRIOR, XK_Next, VK_NEXT,

    // modifiers

    XK_Shift_L, VK_SHIFT, XK_Shift_R, VK_SHIFT, XK_Shift_Lock, VK_SHIFT, XK_Control_L, VK_CONTROL, XK_Control_R, VK_CONTROL,
    //    XK_Meta_L,                  Qt::Key_Meta,
    //    XK_Meta_R,                  Qt::Key_Meta,
    XK_Alt_L, VK_MENU, XK_Alt_R, VK_MENU, XK_Caps_Lock, VK_CAPITAL, XK_Num_Lock, VK_NUMLOCK, XK_Scroll_Lock, VK_SCROLL,
    //    XK_Super_L,                 Qt::Key_Super_L,
    //    XK_Super_R,                 Qt::Key_Super_R,
    XK_Menu, VK_MENU,
    //    XK_Hyper_L,                 Qt::Key_Hyper_L,
    //    XK_Hyper_R,                 Qt::Key_Hyper_R,
    XK_Help, VK_HELP,
    //    0x1000FF74,                 Qt::Key_Backtab,        // hardcoded HP backtab
    0x1005FF10, VK_F11, // hardcoded Sun F36 (labeled F11)
    0x1005FF11, VK_F12, // hardcoded Sun F37 (labeled F12)

    // numeric and function keypad keys

    XK_KP_Space, VK_SPACE, XK_KP_Tab, VK_TAB, XK_KP_Enter, VK_RETURN,
    // XK_KP_F1,                 Qt::Key_F1,
    // XK_KP_F2,                 Qt::Key_F2,
    // XK_KP_F3,                 Qt::Key_F3,
    // XK_KP_F4,                 Qt::Key_F4,
    XK_KP_Home, VK_HOME, XK_KP_Left, VK_LEFT, XK_KP_Up, VK_UP, XK_KP_Right, VK_RIGHT, XK_KP_Down, VK_DOWN, XK_KP_Prior, VK_PRIOR, XK_KP_Next, VK_NEXT, XK_KP_End, VK_END, XK_KP_Begin, VK_CLEAR, XK_KP_Insert, VK_INSERT, XK_KP_Delete, VK_DELETE, XK_KP_Equal, VK_OEM_NEC_EQUAL, XK_KP_Multiply, VK_MULTIPLY, XK_KP_Add, VK_ADD, XK_KP_Separator, VK_SEPARATOR, XK_KP_Subtract, VK_SUBTRACT, XK_KP_Decimal, VK_DECIMAL, XK_KP_Divide, VK_DIVIDE,

    // International input method support keys

    // International & multi-key character composition
    //    XK_ISO_Level3_Shift,        Qt::Key_AltGr,
    //    XK_Multi_key,               Qt::Key_Multi_key,
    //    XK_Codeinput,               Qt::Key_Codeinput,
    //    XK_SingleCandidate,         Qt::Key_SingleCandidate,
    //    XK_MultipleCandidate,       Qt::Key_MultipleCandidate,
    //    XK_PreviousCandidate,       Qt::Key_PreviousCandidate,

    // Misc Functions
    XK_Mode_switch, VK_MODECHANGE,
    //    XK_script_switch,           Qt::Key_Mode_switch,

    // Japanese keyboard support
    XK_Kanji, VK_KANJI,

    XK_plus, VK_OEM_PLUS, XK_comma, VK_OEM_COMMA, XK_minus, VK_OEM_MINUS, XK_period, VK_OEM_PERIOD, XK_apostrophe, VK_OEM_7,
    // 标点键的未移位 keysym 也要映射到 VK_OEM_*，与 Windows 上按 ';' 得到
    // VK_OEM_1 的约定一致；否则快捷键控件捕获到的是 ASCII 值（';'=59），
    // 与配置里保存的 VK_OEM_1（186）不一致。
    XK_semicolon, VK_OEM_1, XK_equal, VK_OEM_PLUS, XK_slash, VK_OEM_2, XK_grave, VK_OEM_3,
    XK_bracketleft, VK_OEM_4, XK_backslash, VK_OEM_5, XK_bracketright, VK_OEM_6,
//    XK_Muhenkan,                Qt::Key_Muhenkan,
// XK_Henkan_Mode,           Qt::Key_Henkan_Mode,
// XK_Henkan_Mode,             Qt::Key_Henkan,
// XK_Henkan,                  Qt::Key_Henkan,
// XK_Romaji,                  Qt::Key_Romaji,
// XK_Hiragana,                Qt::Key_Hiragana,
// XK_Katakana,                Qt::Key_Katakana,
// XK_Hiragana_Katakana,       Qt::Key_Hiragana_Katakana,
// XK_Zenkaku,                 Qt::Key_Zenkaku,
// XK_Hankaku,                 Qt::Key_Hankaku,
// XK_Zenkaku_Hankaku,         Qt::Key_Zenkaku_Hankaku,
// XK_Touroku,                 Qt::Key_Touroku,
// XK_Massyo,                  Qt::Key_Massyo,
// XK_Kana_Lock,               Qt::Key_Kana_Lock,
// XK_Kana_Shift,              Qt::Key_Kana_Shift,
// XK_Eisu_Shift,              Qt::Key_Eisu_Shift,
// XK_Eisu_toggle,             Qt::Key_Eisu_toggle,
// XK_Kanji_Bangou,          Qt::Key_Kanji_Bangou,
// XK_Zen_Koho,              Qt::Key_Zen_Koho,
// XK_Mae_Koho,              Qt::Key_Mae_Koho,
// XK_Kanji_Bangou,            Qt::Key_Codeinput,
// XK_Zen_Koho,                Qt::Key_MultipleCandidate,
// XK_Mae_Koho,                Qt::Key_PreviousCandidate,

#ifdef XK_KOREAN
    // Korean keyboard support
    XK_Hangul, VK_HANGUL,
    // XK_Hangul_Start,            Qt::Key_Hangul_Start,
    // XK_Hangul_End,              Qt::Key_Hangul_End,
    // XK_Hangul_Hanja,            Qt::Key_Hangul_Hanja,
    // XK_Hangul_Jamo,             Qt::Key_Hangul_Jamo,
    // XK_Hangul_Romaja,           Qt::Key_Hangul_Romaja,
    // XK_Hangul_Codeinput,      Qt::Key_Hangul_Codeinput,
    // XK_Hangul_Codeinput,        Qt::Key_Codeinput,
    // XK_Hangul_Jeonja,           Qt::Key_Hangul_Jeonja,
    // XK_Hangul_Banja,            Qt::Key_Hangul_Banja,
    // XK_Hangul_PreHanja,         Qt::Key_Hangul_PreHanja,
    // XK_Hangul_PostHanja,        Qt::Key_Hangul_PostHanja,
    // XK_Hangul_SingleCandidate,Qt::Key_Hangul_SingleCandidate,
    // XK_Hangul_MultipleCandidate,Qt::Key_Hangul_MultipleCandidate,
    // XK_Hangul_PreviousCandidate,Qt::Key_Hangul_PreviousCandidate,
    // XK_Hangul_SingleCandidate,  Qt::Key_SingleCandidate,
    // XK_Hangul_MultipleCandidate,Qt::Key_MultipleCandidate,
    // XK_Hangul_PreviousCandidate,Qt::Key_PreviousCandidate,
    // XK_Hangul_Special,          Qt::Key_Hangul_Special,
    // XK_Hangul_switch,         Qt::Key_Hangul_switch,
    XK_Hangul_switch, VK_MODECHANGE,
#endif // XK_KOREAN

    // dead keys
    // XK_dead_grave,              Qt::Key_Dead_Grave,
    // XK_dead_acute,              Qt::Key_Dead_Acute,
    // XK_dead_circumflex,         Qt::Key_Dead_Circumflex,
    // XK_dead_tilde,              Qt::Key_Dead_Tilde,
    // XK_dead_macron,             Qt::Key_Dead_Macron,
    // XK_dead_breve,              Qt::Key_Dead_Breve,
    // XK_dead_abovedot,           Qt::Key_Dead_Abovedot,
    // XK_dead_diaeresis,          Qt::Key_Dead_Diaeresis,
    // XK_dead_abovering,          Qt::Key_Dead_Abovering,
    // XK_dead_doubleacute,        Qt::Key_Dead_Doubleacute,
    // XK_dead_caron,              Qt::Key_Dead_Caron,
    // XK_dead_cedilla,            Qt::Key_Dead_Cedilla,
    // XK_dead_ogonek,             Qt::Key_Dead_Ogonek,
    // XK_dead_iota,               Qt::Key_Dead_Iota,
    // XK_dead_voiced_sound,       Qt::Key_Dead_Voiced_Sound,
    // XK_dead_semivoiced_sound,   Qt::Key_Dead_Semivoiced_Sound,
    // XK_dead_belowdot,           Qt::Key_Dead_Belowdot,
    // XK_dead_hook,               Qt::Key_Dead_Hook,
    // XK_dead_horn,               Qt::Key_Dead_Horn,
};

class SKeyMap {
  public:
    SKeyMap()
    {
        qsort(KeyTbl, ARRAYSIZE(KeyTbl), sizeof(KeyMap), KeyMapComp);
    }

    uint32_t Keysym2Vk(xcb_keysym_t sym) const
    {
        KeyMap *p = (KeyMap *)bsearch(&sym, KeyTbl, ARRAYSIZE(KeyTbl), sizeof(KeyMap), KeyMapComp);
        if (!p)
            return 0;
        return p->vk;
    }
};

static SKeyMap s_keyMap;

SKeyboard::SKeyboard(SConnection *conn)
    : m_conn(conn)
    , m_autorepeat_code(0)
    , m_repeatCount(0)
    , xkb_context(0)
    , xkb_keymap(0)
    , xkb_state_4_convert(0)
    , xkb_state_4_vt(0)
    , latin_keymap(0)
    , m_hasLatinLayout(false)
    , m_config(false)
{
    memset(&xkb_names, 0, sizeof(xkb_names));
    memset(m_byKeyboardState, 0, sizeof(m_byKeyboardState));
    m_key_symbols = xcb_key_symbols_alloc(m_conn->connection);
    updateModifiers();
    updateKeymap();
}

SKeyboard::~SKeyboard()
{
    xkb_state_unref(xkb_state_4_convert);
    xkb_state_unref(xkb_state_4_vt);
    xkb_keymap_unref(xkb_keymap);
    xkb_context_unref(xkb_context);
    xkb_keymap_unref(latin_keymap);

    xcb_key_symbols_free(m_key_symbols);
    clearXKBConfig();
}

xcb_connection_t *SKeyboard::xcb_connection()
{
    return m_conn->connection;
}

UINT SKeyboard::mapVirtualKey(UINT code, UINT type) const
{
    UINT ret = 0;
    switch (type)
    {
    case MAPVK_VK_TO_VSC_EX:
    case MAPVK_VK_TO_VSC:
    {
        ret = lookVkMap(code);
        break;
    }
    case MAPVK_VSC_TO_VK:
    case MAPVK_VSC_TO_VK_EX:
    {
        xcb_keysym_t keySym = xkb_state_key_get_one_sym(xkb_state_4_convert, code);
        ret = keySymToVk(keySym, 0);
        break;
    }
    case MAPVK_VK_TO_CHAR:
    {
        // 不含修饰键时应产生的字符。Win32 对不可打印键返回 0。
        // SOUI 的 SAccelerator::GetKeyName 依赖它把标点类快捷键
        // （VK_OEM_*）显示成字符；未实现时返回未初始化值，热键控件
        // 会得到空文本、测量高度为 0。
        if ((code >= '0' && code <= '9') || (code >= 'A' && code <= 'Z'))
        {
            ret = code;
            break;
        }
        switch (code)
        {
        case VK_OEM_1:
            ret = ';';
            break;
        case VK_OEM_2:
            ret = '/';
            break;
        case VK_OEM_3:
            ret = '`';
            break;
        case VK_OEM_4:
            ret = '[';
            break;
        case VK_OEM_5:
            ret = '\\';
            break;
        case VK_OEM_6:
            ret = ']';
            break;
        case VK_OEM_7:
            ret = '\'';
            break;
        case VK_OEM_PLUS:
            ret = '=';
            break;
        case VK_OEM_COMMA:
            ret = ',';
            break;
        case VK_OEM_MINUS:
            ret = '-';
            break;
        case VK_OEM_PERIOD:
            ret = '.';
            break;
        case VK_SPACE:
            ret = ' ';
            break;
        }
        break;
    }
    default:
        // FIXME_(keyboard)("unknown type %d\n", type);
        return 0;
    }
    return ret;
}

void SKeyboard::readXKBConfig()
{
    clearXKBConfig();
    xcb_generic_error_t *error;
    xcb_get_property_cookie_t cookie;
    xcb_get_property_reply_t *config_reply;

    xcb_connection_t *c = xcb_connection();
    if(!m_conn->screen)
    {
        qWarning0("Qt: Screen is NULL in readXKBConfig, cannot read XKB configuration");
        return;
    }
    xcb_window_t rootWindow = m_conn->screen->root;

    cookie = xcb_get_property(c, 0, rootWindow, m_conn->atoms._XKB_RULES_NAMES, XCB_ATOM_STRING, 0, 1024);

    config_reply = xcb_get_property_reply(c, cookie, &error);
    if (!config_reply)
    {
        qWarning0("Qt: Couldn't interpret the _XKB_RULES_NAMES property");
        return;
    }
    char *xkb_config = (char *)xcb_get_property_value(config_reply);
    int length = xcb_get_property_value_length(config_reply);

    // on old X servers xkb_config can be 0 even if config_reply indicates a succesfull read
    if (!xkb_config || length == 0)
        return;
    // ### TODO some X servers don't set _XKB_RULES_NAMES at all, in these cases it is filled
    // with gibberish, we would need to do some kind of sanity check

    char *names[5] = { 0, 0, 0, 0, 0 };
    char *p = xkb_config, *end = p + length;
    int i = 0;
    // The result from xcb_get_property_value() is not necessarily \0-terminated,
    // we need to make sure that too many or missing '\0' symbols are handled safely.
    do
    {
        uint len = strnlen(p, length);
        names[i++] = p;
        p += len + 1;
        length -= len + 1;
    } while (p < end || i < 5);

    xkb_names.rules = strdup(names[0]);
    xkb_names.model = strdup(names[1]);
    xkb_names.layout = strdup(names[2]);
    xkb_names.variant = strdup(names[3]);
    xkb_names.options = strdup(names[4]);

    free(config_reply);
}

void SKeyboard::clearXKBConfig()
{
    if (xkb_names.rules)
        free((void *)xkb_names.rules);
    if (xkb_names.model)
        free((void *)xkb_names.model);
    if (xkb_names.layout)
        free((void *)xkb_names.layout);
    if (xkb_names.variant)
        free((void *)xkb_names.variant);
    if (xkb_names.options)
        free((void *)xkb_names.options);
    memset(&xkb_names, 0, sizeof(xkb_names));
}

void SKeyboard::updateKeymap()
{
    m_config = true;
    // set xkb context object
    if (!xkb_context)
    {
        xkb_context = xkb_context_new((xkb_context_flags)0);
        // log only critical errors, we do our own error logging from printKeymapError()
        xkb_context_set_log_level(xkb_context, (xkb_log_level)XKB_LOG_LEVEL_CRITICAL);
    }
    // update xkb keymap object
    if (xkb_keymap)
    {
        xkb_keymap_unref(xkb_keymap);
        xkb_keymap = 0;
    }

    struct xkb_state *new_state = 0, *new_state_4_vt = 0;

    {
        // Compile a keymap from RMLVO (rules, models, layouts, variants and options) names
        readXKBConfig();
        xkb_keymap = xkb_keymap_new_from_names(xkb_context, &xkb_names, (xkb_keymap_compile_flags)0);
        if (!xkb_keymap)
        {
            // last fallback is to used hard-coded keymap name, see DEFAULT_XKB_* in xkbcommon.pri
            SLOG_STMW() << "swinx: Could not determine keyboard configuration data"
                           " from X server, will use hard-coded keymap configuration.";
            clearXKBConfig();
            xkb_keymap = xkb_keymap_new_from_names(xkb_context, &xkb_names, (xkb_keymap_compile_flags)0);
        }
        if (xkb_keymap)
        {
            new_state = xkb_state_new(xkb_keymap);
            new_state_4_vt = xkb_state_new(xkb_keymap);
        }
        else
        {
            SLOG_STMW() << ("swinx: Failed to compile a keymap!");
            m_config = false;
            return;
        }
    }
    if (!new_state || !new_state_4_vt)
    {
        SLOG_STMW() << ("swinx: Failed to create xkb state!");
        m_config = false;
        return;
    }
    // update xkb state object
    if (xkb_state_4_convert)
    {
        xkb_state_unref(xkb_state_4_convert);
        xkb_state_4_convert = 0;
    }
    xkb_state_4_convert = new_state;

    if (xkb_state_4_vt)
    {
        xkb_state_unref(xkb_state_4_vt);
        xkb_state_4_vt = 0;
    }
    xkb_state_4_vt = new_state_4_vt;
    updateXKBMods();

    checkForLatinLayout();
}

void SKeyboard::checkForLatinLayout()
{
    m_hasLatinLayout = false;
    const xkb_layout_index_t layoutCount = xkb_keymap_num_layouts(xkb_keymap);
    const xcb_keycode_t minKeycode = m_conn->m_setup->min_keycode;
    const xcb_keycode_t maxKeycode = m_conn->m_setup->max_keycode;
    struct xkb_state *kb_state = xkb_state_new(xkb_keymap);
    for (xkb_layout_index_t layout = 0; layout < layoutCount; ++layout)
    {
        xkb_state_update_mask(kb_state, 0, 0, 0, 0, 0, layout);
        for (xcb_keycode_t code = minKeycode; code < maxKeycode; ++code)
        {
            xkb_keysym_t sym = xkb_state_key_get_one_sym(kb_state, code);
            // if layout can produce any of these latin letters (chosen
            // arbitrarily) then it must be a latin key based layout
            if (sym == XK_q || sym == XK_a || sym == XK_e)
            {
                m_hasLatinLayout = true;
                xkb_state_unref(kb_state);
                return;
            }
        }
    }
    xkb_state_unref(kb_state);
}

xkb_layout_index_t SKeyboard::getLayoutCount() const
{
    return xkb_keymap ? xkb_keymap_num_layouts(xkb_keymap) : 1;
}

void SKeyboard::setActiveGroup(xkb_layout_index_t group)
{
    const xkb_layout_index_t count = getLayoutCount();
    if (count == 0)
        return;
    if (group >= count)
        group = count - 1;
    m_activeGroup = group;
    // 切换两个 state 的 group（XKB group 是 xkb_state_update_mask 的第 4 个参数），
    // 保留现有 mods，使其立即影响 onKeyEvent 的按键翻译。
    struct
    {
        struct xkb_state **pp;
    } states[] = {{&xkb_state_4_convert}, {&xkb_state_4_vt}};
    for (auto &s : states)
    {
        struct xkb_state *st = *s.pp;
        if (!st)
            continue;
        const uint32_t d = xkb_state_serialize_mods(st, XKB_STATE_MODS_DEPRESSED);
        const uint32_t l = xkb_state_serialize_mods(st, XKB_STATE_MODS_LATCHED);
        const uint32_t k = xkb_state_serialize_mods(st, XKB_STATE_MODS_LOCKED);
        xkb_state_update_mask(st, d, l, k, group, 0, 0);
    }
}

void SKeyboard::updateXKBMods()
{
    xkb_mods.shift = xkb_keymap_mod_get_index(xkb_keymap, XKB_MOD_NAME_SHIFT);
    xkb_mods.lock = xkb_keymap_mod_get_index(xkb_keymap, XKB_MOD_NAME_CAPS);
    xkb_mods.control = xkb_keymap_mod_get_index(xkb_keymap, XKB_MOD_NAME_CTRL);
    xkb_mods.mod1 = xkb_keymap_mod_get_index(xkb_keymap, "Mod1");
    xkb_mods.mod2 = xkb_keymap_mod_get_index(xkb_keymap, "Mod2");
    xkb_mods.mod3 = xkb_keymap_mod_get_index(xkb_keymap, "Mod3");
    xkb_mods.mod4 = xkb_keymap_mod_get_index(xkb_keymap, "Mod4");
    xkb_mods.mod5 = xkb_keymap_mod_get_index(xkb_keymap, "Mod5");
}

uint32_t SKeyboard::xkbModMask(uint16_t state)
{
    uint32_t xkb_mask = 0;

    if ((state & XCB_MOD_MASK_SHIFT) && xkb_mods.shift != XKB_MOD_INVALID)
        xkb_mask |= (1 << xkb_mods.shift);
    if ((state & XCB_MOD_MASK_LOCK) && xkb_mods.lock != XKB_MOD_INVALID)
        xkb_mask |= (1 << xkb_mods.lock);
    if ((state & XCB_MOD_MASK_CONTROL) && xkb_mods.control != XKB_MOD_INVALID)
        xkb_mask |= (1 << xkb_mods.control);
    if ((state & XCB_MOD_MASK_1) && xkb_mods.mod1 != XKB_MOD_INVALID)
        xkb_mask |= (1 << xkb_mods.mod1);
    if ((state & XCB_MOD_MASK_2) && xkb_mods.mod2 != XKB_MOD_INVALID)
        xkb_mask |= (1 << xkb_mods.mod2);
    if ((state & XCB_MOD_MASK_3) && xkb_mods.mod3 != XKB_MOD_INVALID)
        xkb_mask |= (1 << xkb_mods.mod3);
    if ((state & XCB_MOD_MASK_4) && xkb_mods.mod4 != XKB_MOD_INVALID)
        xkb_mask |= (1 << xkb_mods.mod4);
    if ((state & XCB_MOD_MASK_5) && xkb_mods.mod5 != XKB_MOD_INVALID)
        xkb_mask |= (1 << xkb_mods.mod5);

    return xkb_mask;
}

void SKeyboard::updateXKBStateFromState(struct xkb_state *kb_state, uint16_t state)
{
    const uint32_t modsDepressed = xkb_state_serialize_mods(kb_state, XKB_STATE_MODS_DEPRESSED);
    const uint32_t modsLatched = xkb_state_serialize_mods(kb_state, XKB_STATE_MODS_LATCHED);
    const uint32_t modsLocked = xkb_state_serialize_mods(kb_state, XKB_STATE_MODS_LOCKED);
    const uint32_t xkbMask = xkbModMask(state);

    const uint32_t latched = modsLatched & xkbMask;
    const uint32_t locked = modsLocked & xkbMask;
    uint32_t depressed = modsDepressed & xkbMask;
    // set modifiers in depressed if they don't appear in any of the final masks
    depressed |= ~(depressed | latched | locked) & xkbMask;

    // bits 13 and 14 report the state keyboard group（XKB group，由 IM 管理）
    const xkb_layout_index_t group = (xkb_layout_index_t)((state >> 13) & 3);
    const xkb_state_component newState = xkb_state_update_mask(kb_state, depressed, latched, locked, 0, 0, group);

    if ((newState & XKB_STATE_LAYOUT_EFFECTIVE) == XKB_STATE_LAYOUT_EFFECTIVE)
    {
        // 系统真实键盘布局（XKB group）变化时同步 m_activeGroup，使
        // SConnection::GetKeyboardLayout 首次惰性初始化能反映当前真实输入法，
        // 而不是一直停留在初始 group 0。XKB group 由 IM 实际管理，这里只跟随。
        m_activeGroup = group;
    }
}

uint32_t SKeyboard::translateModifiers(int s) const
{
    UINT ret = 0;
    if (s & XCB_MOD_MASK_SHIFT)
        ret |= XCB_MOD_MASK_SHIFT;
    if (s & XCB_MOD_MASK_CONTROL)
        ret |= XCB_MOD_MASK_CONTROL;
    if (s & rmod_masks.alt)
        ret |= XCB_MOD_MASK_1;
    return ret;
}

int SKeyboard::lookVkMap(xcb_keysym_t key) const
{
    return s_keyMap.Keysym2Vk(key);
}

char SKeyboard::scanCodeToAscii(xcb_keycode_t code)
{
    char szBuf[2];
    const int size = xkb_state_key_get_utf8(xkb_state_4_convert, code, szBuf, 2);
    if (size <= 0)
        return 0;
    return szBuf[0];
}

int SKeyboard::keySymToVk(xcb_keysym_t keysym, UINT modifiers __attribute__((unused))) const
{
    int code = lookVkMap(keysym);
    if (code != 0)
        return code;
    if (keysym < 128)
    {
        code = isprint(keysym) ? toupper(keysym) : 0;
    }
    else if (keysym >= XK_F1 && keysym <= XK_F35)
    {
        // function keys
        code = VK_F1 + ((int)keysym - XK_F1);
    }
    else if (keysym >= XK_KP_Space && keysym <= XK_KP_9)
    {
        if (keysym >= XK_KP_0)
        {
            // numeric keypad keys
            code = VK_NUMPAD0 + ((int)keysym - XK_KP_0);
        }
    }
    return code;
}

uint32_t SKeyboard::onKeyEvent(bool bPress, xcb_keycode_t code, uint16_t state, xcb_timestamp_t ts __attribute__((unused)))
{
    xkb_state_update_key(xkb_state_4_convert, code, bPress ? XKB_KEY_DOWN : XKB_KEY_UP);
    updateXKBStateFromState(xkb_state_4_convert, state);
    xcb_keysym_t sym = xkb_state_key_get_one_sym(xkb_state_4_vt, code);
    uint32_t modifiers = translateModifiers(state);

    uint32_t vk = keySymToVk(sym, modifiers);
    if (bPress)
    {
        if (m_autorepeat_code == code)
        {
            m_repeatCount++;
        }
        else
        {
            m_autorepeat_code = code;
            m_repeatCount = 0;
        }
    }

    if (bPress)
        m_byKeyboardState[vk] = 0x80;
    else
        m_byKeyboardState[vk] = 0x00;
    if (vk == VK_CAPITAL)
    {
        m_byKeyboardState[vk] |= xkb_state_led_name_is_active(xkb_state_4_convert, XKB_LED_NAME_CAPS) ? 0x01 : 0x00;
    }
    if (vk == VK_NUMLOCK)
    {
        m_byKeyboardState[vk] |= xkb_state_led_name_is_active(xkb_state_4_convert, XKB_LED_NAME_NUM) ? 0x01 : 0x00;
    }
    if (vk == VK_SCROLL)
    {
        m_byKeyboardState[vk] |= xkb_state_led_name_is_active(xkb_state_4_convert, XKB_LED_NAME_SCROLL) ? 0x01 : 0x00;
    }
    if (vk >= VK_SHIFT && vk <= VK_MENU)
    {
        m_byKeyboardState[vk] = bPress ? 0x80 : 0x00;
    }
    else
    {
        m_byKeyboardState[VK_SHIFT] = (modifiers & XCB_MOD_MASK_SHIFT) ? 0x80 : 0x00;
        m_byKeyboardState[VK_CONTROL] = (modifiers & XCB_MOD_MASK_CONTROL) ? 0x80 : 0x00;
        m_byKeyboardState[VK_MENU] = (modifiers & XCB_MOD_MASK_1) ? 0x80 : 0x00;
    }
    return vk;
}

//update control key state from mouse event.
void SKeyboard::onMouseEvent(uint16_t state)
{
    m_byKeyboardState[VK_SHIFT] = (state & XCB_KEY_BUT_MASK_SHIFT)?0x80:0x00;
    m_byKeyboardState[VK_CONTROL] = (state & XCB_KEY_BUT_MASK_CONTROL)?0x80:0x00;

    m_byKeyboardState[VK_MENU] = (state & XCB_KEY_BUT_MASK_MOD_1)?0x80:0x00;
    m_byKeyboardState[VK_LWIN] = m_byKeyboardState[VK_RWIN] = (state & XCB_KEY_BUT_MASK_MOD_4)?0x80:0x00;

    m_byKeyboardState[VK_LBUTTON] = (state & XCB_BUTTON_MASK_1)?0x80:0x00;
    m_byKeyboardState[VK_MBUTTON] = (state & XCB_BUTTON_MASK_2)?0x80:0x00;
    m_byKeyboardState[VK_RBUTTON] = (state & XCB_BUTTON_MASK_3)?0x80:0x00;
}

void SKeyboard::onMappingNotifyEvent(xcb_mapping_notify_event_t *event)
{
    updateKeymap();
    xcb_refresh_keyboard_mapping(m_key_symbols, event);
    updateModifiers();
}

void SKeyboard::setKeyState(uint8_t vk, BYTE state)
{
    m_byKeyboardState[vk] = state;
}

void SKeyboard::updateModifiers()
{
    // The core protocol does not provide a convenient way to determine the mapping
    // of modifier bits. Clients must retrieve and search the modifier map to determine
    // the keycodes bound to each modifier, and then retrieve and search the keyboard
    // mapping to determine the keysyms bound to the keycodes. They must repeat this
    // process for all modifiers whenever any part of the modifier mapping is changed.
    memset(&rmod_masks, 0, sizeof(rmod_masks));

    xcb_generic_error_t *error = 0;
    xcb_connection_t *conn = xcb_connection();
    xcb_get_modifier_mapping_cookie_t modMapCookie = xcb_get_modifier_mapping(conn);
    xcb_get_modifier_mapping_reply_t *modMapReply = xcb_get_modifier_mapping_reply(conn, modMapCookie, &error);
    if (error)
    {
        DBG_LOG("Qt: failed to get modifier mapping");
        free(error);
        return;
    }

    // for Alt and Meta L and R are the same
    static const xcb_keysym_t symbols[] = { XK_Alt_L, XK_Meta_L, XK_Mode_switch, XK_Super_L, XK_Super_R, XK_Hyper_L, XK_Hyper_R };
    static const size_t numSymbols = sizeof symbols / sizeof *symbols;

    // Figure out the modifier mapping, ICCCM 6.6
    xcb_keycode_t *modKeyCodes[numSymbols];
    for (size_t i = 0; i < numSymbols; ++i)
        modKeyCodes[i] = xcb_key_symbols_get_keycode(m_key_symbols, symbols[i]);

    xcb_keycode_t *modMap = xcb_get_modifier_mapping_keycodes(modMapReply);
    const int w = modMapReply->keycodes_per_modifier;
    for (size_t i = 0; i < numSymbols; ++i)
    {
        for (int bit = 0; bit < 8; ++bit)
        {
            uint mask = 1 << bit;
            for (int x = 0; x < w; ++x)
            {
                xcb_keycode_t keyCode = modMap[x + bit * w];
                xcb_keycode_t *itk = modKeyCodes[i];
                while (itk && *itk != XCB_NO_SYMBOL)
                    if (*itk++ == keyCode)
                    {
                        uint sym = symbols[i];
                        if ((sym == XK_Alt_L || sym == XK_Alt_R))
                            rmod_masks.alt = mask;
                        if ((sym == XK_Meta_L || sym == XK_Meta_R))
                            rmod_masks.meta = mask;
                        if (sym == XK_Mode_switch)
                            rmod_masks.altgr = mask;
                        if ((sym == XK_Super_L) || (sym == XK_Super_R))
                            rmod_masks.super = mask;
                        if ((sym == XK_Hyper_L) || (sym == XK_Hyper_R))
                            rmod_masks.hyper = mask;
                    }
            }
        }
    }

    for (size_t i = 0; i < numSymbols; ++i)
        free(modKeyCodes[i]);
    free(modMapReply);
    resolveMaskConflicts();
}

void SKeyboard::resolveMaskConflicts()
{
    // if we don't have a meta key (or it's hidden behind alt), use super or hyper to generate
    // Qt::Key_Meta and Qt::MetaModifier, since most newer XFree86/Xorg installations map the Windows
    // key to Super
    if (rmod_masks.alt == rmod_masks.meta)
        rmod_masks.meta = 0;

    if (rmod_masks.meta == 0)
    {
        // no meta keys... s/meta/super,
        rmod_masks.meta = rmod_masks.super;
        if (rmod_masks.meta == 0)
        {
            // no super keys either? guess we'll use hyper then
            rmod_masks.meta = rmod_masks.hyper;
        }
    }
}

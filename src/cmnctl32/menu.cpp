#include "../nativewnd.h"
#include <menu.h>
#include <map>
#include <string>
#include <vector>
#include <memory>
#include <list>
#include <cstdlib>
#include <cstring>
#include "builtin_classname.h"
#include "../tostring.h"
#include "../log.h"

#define kLogTag "Menu"

#define DEFAULT_ITEM_HEIGHT    30
#define DEFAULT_MIN_ITEM_WIDTH 100
#define TIMERID_POPSUBMENU     100
#define TIMESPAN_PUPUPSUBMENU  500
/* 菜单循环会阻塞在 WaitMessage 上，用它定期唤醒并复查「菜单是否仍在前台」。 */
#define TIMERID_MENU_POLL  101
#define TIMESPAN_MENU_POLL 15
/* 菜单项超出屏幕高度时的滚动条箭头自动重复：按下先等待再连续步进。 */
#define TIMERID_MENU_SCROLL     102
#define TIMESPAN_SCROLL_DELAY   300
#define TIMESPAN_SCROLL_REPEAT  60

/* 菜单项标志里「类型」与「状态」分属两个独立位域。MENUITEMINFO 的 fType /
 * fState 与内部 m_uMenuFlag 共用一份存储，读写时必须按各自掩码拆分，不能
 * 像早期实现那样把整个 uFlag 原样当成 fState 或 fType 返回。 */
#define MENU_TYPE_MASK  (MF_BITMAP | MF_MENUBARBREAK | MF_MENUBREAK | MF_OWNERDRAW | MFT_RADIOCHECK | MF_SEPARATOR)
#define MENU_STATE_MASK (MFS_GRAYED | MF_CHECKED | MF_HILITE | MF_DEFAULT)

#if defined(__APPLE__)
/* 由 cocoa 平台层（SNsWindow.mm）实现：菜单跟踪期间补发鼠标移动，并在
 * 点击其它应用时结束菜单循环。 */
extern "C" void swinxBeginMenuTracking(HWND hMenu);
extern "C" void swinxEndMenuTracking(HWND hMenu);
/* 每个菜单轮询定时器调用一次，按光标位置补发 WM_MOUSEMOVE 驱动 hover。 */
extern "C" void swinxMenuPumpHover();
#endif

#define WIDTH_MENU_INIT 10000
#define WIDTH_MENU_MAX  2000
#define WIDTH_MENU_MIN  100.f

#define Y_MIDFLAG  L"-1000px"
#define Y_IMIDFLAG (-1000)

#define MENU_CHECK_BASE_SIZE   16 // 96 DPI 下复选标记的默认宽高
#define MENU_CHECK_TO_TEXT_GAP 10 // 标记槽右侧到文字的留白
#define MENU_TRAILING_PAD      20 // 菜单项右侧总留白（文字右边距 + 箭头/富余）

static SIZE GetMenuCheckMarkSize()
{
    LONG dim = ::GetMenuCheckMarkDimensions();
    SIZE size = { (LONG)LOWORD(dim), (LONG)HIWORD(dim) };
    if (size.cx <= 0 || size.cy <= 0)
    {
        size.cx = size.cy = MENU_CHECK_BASE_SIZE;
    }
    return size;
}

static int GetMenuCheckAreaWidth()
{
    return GetMenuCheckMarkSize().cx + MENU_CHECK_TO_TEXT_GAP;
}

class CMenu;

class SMenuItem {

    friend class CMenu;

  public:
    SMenuItem(CMenu *pOwnerMenu);

    ~SMenuItem();

    CMenu *GetSubMenu();

    CMenu *GetOwnerMenu();

    WCHAR GetHotKey() const;

    void SetText(LPCSTR pszTitle);
    // 禁用有两种情况，变灰+不变灰
    bool IsEnable() const;

    void SetSelect(bool bSel);

    void SetCheck(bool bCheck);

    UINT GetDrawState() const;

    SIZE GetItemSize(HDC hdc);

    bool IsOwnerDraw() const;

    bool IsSeparator() const;

    bool IsPopup() const;

    void SetPopup(bool bPopup);

  protected:
    void OnSubMenuHided(BOOL bUncheckItem);

    void SetMenuFlag(UINT uFlag);

    void ModifyMenuFlag(UINT uFlag);

  protected:
    UINT m_uMenuFlag = MF_ENABLED;

    UINT m_id = 0;

    SIZE m_size = { DEFAULT_MIN_ITEM_WIDTH, DEFAULT_ITEM_HEIGHT };

    std::shared_ptr<CMenu> m_pSubMenu;

    CMenu *m_pOwnerMenu = nullptr;

    WCHAR m_cHotKey;
    LPCSTR m_data = nullptr;
    std::string m_strTitle;
};

class CMenu : public CNativeWnd {
    friend class SMenuItem;
    friend class SMenuRunData;
    typedef CNativeWnd __baseCls;

    DWORD m_dwContextHelpId;

    std::vector<SMenuItem> m_lsMenuItem;

    int m_iSelItem = -1;

    /* 滚动状态：m_iScrollOffset 是内容区顶部相对第一项顶部的像素偏移。
     * 只有总高度超过可用高度（屏幕/工作区或 MIM_MAXHEIGHT）时才启用滚动，
     * 此时窗口顶部/底部各留一条箭头区，内容区高度 m_iContentHeight。 */
    bool m_bScrollable = false;
    int m_iScrollOffset = 0;
    int m_iScrollArrowH = 0;
    int m_iContentHeight = 0;
    int m_iTotalHeight = 0;
    int m_iScrollArrowPressed = 0; // 0=无，-1=上箭头，+1=下箭头
    int m_iHoverArrow = 0;         // 0=无，-1=上箭头，+1=下箭头
    int m_iWheelRemainder = 0;
    int m_cyMax = 0;               // MIM_MAXHEIGHT 设置的像素上限，0 表示不限

  protected:
    int GetNextMenuItem(int iItem, BOOL bForword);

    void DrawItemLoop(HDC memdc, RECT clentRc);

    SIZE CalcMenuSize();

    void InvalidateItem(int iItem);

    void InvalidateScrollArea();

    int Pos2Item(POINT pt) const;

    int GetContentTop() const
    {
        return m_bScrollable ? m_iScrollArrowH : 0;
    }

    int GetContentBottom() const
    {
        return GetContentTop() + m_iContentHeight;
    }

    int GetScrollArrowHeight() const;

    int GetMaxScrollOffset() const;

    void SetScrollOffset(int iOffset, bool bInvalidate = true);

    void EnsureItemVisible(int iItem);

    BOOL ScrollItems(int nItems);

    BOOL ScrollPage(int nDir);

    int HitTestScrollArrow(POINT pt) const;

    void StopScrollRepeat();

    void StartScrollRepeat(int dir);

    void DrawScrollArrow(HDC hdc, const RECT &rc, bool bUp, bool bEnabled);

    SMenuItem *GetMenuItem(int iItem);

    BOOL SelectItem(int iItem);

    /* 退出/隐藏菜单时清理瞬时状态：高亮项、子菜单计时器、滚动重复计时器与
     * 箭头状态。此前 ExitMenu 只把窗口 SW_HIDE 掉，选中/悬挂状态会残留到
     * 下一次 TrackPopupMenu，导致复用同一 HMENU 时首屏出现幽灵高亮。 */
    void OnExitMenu();

    /* 选择项变化时向菜单 owner 发送 WM_MENUSELECT，语义与 Win32 一致：
     * 系统菜单会用它驱动帮助文本、状态栏提示和皮肤预览等界面。iItem 为 -1
     * 时发送 0xFFFF/0xFFFF 表示当前没有选中项。 */
    void NotifyMenuSelect(int iItem);

  public:
    CMenu(SMenuItem *pParent = nullptr);

    virtual ~CMenu(void);

    void SetParent(CMenu *pParent)
    {
        m_pParent = pParent;
    }

    HMENU GetHMenu() const
    {
        return m_hWnd;
    }

  public:
    BOOL CreateMenu();

    UINT GetMenuItemID(int nPos);

    int GetMenuItemCount();

    BOOL InsertMenu(UINT uPosition, UINT uFlags, UINT_PTR nIDNewItem, LPCSTR strText);

    SMenuItem *InsertItemInternal(UINT uPosition, UINT uFlags, UINT_PTR nIDNewItem, LPCSTR lpString, LPCSTR lpData);

    bool ResolveSubMenu(UINT_PTR hSubMenu, CMenu *&pSubMenu) const;

    bool ContainsMenu(CMenu *pTarget);

    BOOL AppendMenu(UINT uFlags, int uIDNewItem, LPCSTR lpNewItem);

    BOOL CheckMenuRadioItem(UINT idFirst, UINT idLast, UINT idCheck, UINT uFlags);

    BOOL CheckMenuItem(UINT uIdCheckItem, UINT uCheck);

    BOOL DeleteMenu(UINT uPosition, UINT uFlags);

    UINT TrackPopupMenu(UINT uFlags, int x, int y, HWND hWnd, LPTPMPARAMS prcRect);

    void DestroyMenu();

    BOOL RemoveMenu(UINT uPosition, UINT uFlags);

    BOOL ModifyMenu(UINT uPosition, UINT uFlags, UINT_PTR uIDNewItem, LPCSTR lpNewItem);

    BOOL ModifyMenuString(UINT uPosition, UINT uFlags, LPCSTR lpItemString);

    DWORD GetContextHelpId() const;

    BOOL SetContextHelpId(DWORD dwId);

    BOOL InsertMenuItem(UINT item, UINT fByPosition, LPCMENUITEMINFOA lpmi);

    BOOL SetMenuItemInfo(UINT item, UINT fByPosition, LPCMENUITEMINFOA lpmi);

    BOOL GetMenuItemInfo(UINT item, UINT fByPosition, LPCMENUITEMINFOA lpmi);

    BOOL EnableMenuItem(UINT uIDEnableItem, UINT uEnable);

    BOOL GetMenuInfo(LPMENUINFO lpMenuInfo);

    BOOL SetMenuInfo(LPCMENUINFO lpMenuInfo);

    BOOL GetItemRect(int iItem, RECT *prc) const;

  public:
    static BOOL EndMenu(int nCmdId = 0);

    CMenu *GetParentItem();

    CMenu *GetSubMenu(int nID, BOOL byCmdId);

    CMenu *GetSubMenu(int nPos);

    SMenuItem *GetMenuItem(int nID, BOOL byCmdId);

  protected:
    SMenuItem *FindItem(UINT id);

    SMenuItem *FindItem(UINT uPos, UINT uFlag);

    void OnMenuEnd();

    int OnMouseActivate(HWND wndTopLevel, UINT nHitTest, UINT message);

    void OnTimer(UINT_PTR timeID);

    void OnKeyDown(UINT nChar, UINT nRepCnt, UINT nFlags);

    void OnPaint(HDC hdc);

    void OnLButtonDown(UINT nFlags, POINT point);

    void OnLButtonUp(UINT nFlags, POINT point);

    void OnMouseMove(UINT nFlags, POINT point);

    void OnMouseLeave();

    BOOL OnMouseWheel(UINT nFlags, short zDelta, POINT pt);

    void OnDestroy();

    BEGIN_MSG_MAP_EX(CMenu)
        MSG_WM_MOUSEMOVE(OnMouseMove)
        MSG_WM_PAINT(OnPaint)
        MSG_WM_MOUSELEAVE(OnMouseLeave)
        MSG_WM_MOUSEWHEEL(OnMouseWheel)
        MSG_WM_LBUTTONDOWN(OnLButtonDown)
        MSG_WM_LBUTTONUP(OnLButtonUp)
        MSG_WM_KEYDOWN(OnKeyDown)
        MSG_WM_TIMER(OnTimer)
        MSG_WM_DESTROY(OnDestroy)
        CHAIN_MSG_MAP(CNativeWnd)
    END_MSG_MAP()

  protected:
    void ShowMenu(UINT uFlag, int x, int y);

    void HideMenu(BOOL bUncheckParentItem);

    void HideSubMenu();

    void RunMenu(HWND hOwner);

    void PopupSubMenu(int iItem, BOOL bCheckFirstItem);

    void OnSubMenuHided(BOOL bUncheckItem);

    void SendInitPopupMenu2Owner(int idx);

    BOOL m_bMenuInitialized;

    CMenu *m_pParent = nullptr;

    ULONG_PTR m_dwMenuData;
    HBRUSH m_hbrBack;
    DWORD m_dwMenuStyle;
};

//--------------------------------------------------------------------------------
template <typename type>
inline bool _IsGoodcbSizePtr(type *var)
{
    return (var != nullptr) && (var->cbSize == sizeof(type));
}

//////////////////////////////////////////////////////////////////////////
class SMenuRunData {
    friend class CMenu;

  public:
    SMenuRunData(HWND hOwner)
        : m_bHasExclude(FALSE)
        , m_bExit(FALSE)
        , m_nCmdID(-1)
        , m_hOwner(hOwner)
    {
        memset(&m_tpmParams, 0, sizeof(m_tpmParams));
    }

    BOOL IsMenuWnd(HWND hWnd)
    {
        for (auto ite : m_lstMenu)
        {
            if (ite && ite->m_hWnd == hWnd)
                return TRUE;
        }
        return FALSE;
    }

    void PushMenu(CMenu *pMenu)
    {
        if (!pMenu)
            return;
        for (auto ite : m_lstMenu)
        {
            if (ite == pMenu)
                return;
        }
        m_lstMenu.push_back(pMenu);
    }

    CMenu *GetMenu()
    {
        if (m_lstMenu.empty())
            return 0;
        return m_lstMenu.back();
    }

    void RemoveMenu(CMenu *pMenu)
    {
        for (auto ite = m_lstMenu.begin(); ite != m_lstMenu.end(); ++ite)
        {
            if (*ite == pMenu)
            {
                m_lstMenu.erase(ite);
                return;
            }
        }
    }

    CMenu *SMenuFromHwnd(HWND hWnd)
    {
        for (auto ite : m_lstMenu)
        {
            if (ite && ite->m_hWnd == hWnd)
                return ite;
        }
        return NULL;
    }

    BOOL IsMenuExited()
    {
        return m_bExit;
    }

    void ExitMenu(int nCmdID)
    {
        std::list<CMenu *> menus;
        menus.swap(m_lstMenu);
        m_bExit = TRUE;
        m_nCmdID = nCmdID;
        /* 先清每个菜单的瞬时状态，再统一隐藏窗口：隐藏会触发平台层的焦点/
         * 激活状态处理，期间不应再有残留的选中项或正在触发的子菜单定时器。 */
        for (auto ite : menus)
        {
            if (ite)
                ite->OnExitMenu();
        }
        for (auto ite : menus)
        {
            if (ite && ::IsWindow(ite->m_hWnd))
                ::ShowWindow(ite->m_hWnd, SW_HIDE);
        }
    }

    int GetCmdID()
    {
        return m_nCmdID;
    }

    HWND GetOwner()
    {
        return m_hOwner;
    }

    void SetExcludeRect(LPTPMPARAMS prcRect)
    {
        if (prcRect && prcRect->cbSize == sizeof(TPMPARAMS))
        {
            m_tpmParams = *prcRect;
            m_bHasExclude = TRUE;
        }
        else
        {
            memset(&m_tpmParams, 0, sizeof(m_tpmParams));
            m_bHasExclude = FALSE;
        }
    }

    LPTPMPARAMS GetExcludeRect()
    {
        return m_bHasExclude ? &m_tpmParams : nullptr;
    }

  protected:
    std::list<CMenu *> m_lstMenu;
    TPMPARAMS m_tpmParams;
    BOOL m_bHasExclude;
    BOOL m_bExit;
    int m_nCmdID;
    HWND m_hOwner;
};

static SMenuRunData *s_MenuData = nullptr;

//////////////////////////////////////////////////////////////////////////
// SMenuItem

SMenuItem::~SMenuItem()
{
}

SMenuItem::SMenuItem(CMenu *pOwnerMenu)
    : m_pOwnerMenu(pOwnerMenu)
    , m_cHotKey(0)
{
}

SIZE SMenuItem::GetItemSize(HDC hdc)
{
    if (IsOwnerDraw())
    {
        if (s_MenuData)
        {
            if (::IsWindow(s_MenuData->GetOwner()))
            {
                MEASUREITEMSTRUCT measureItemStruct{ ODT_MENU, m_id, m_id, 0, 0, (ULONG_PTR)m_data };

                ::SendMessage(s_MenuData->GetOwner(), WM_MEASUREITEM, m_id, (LPARAM)&measureItemStruct);
                m_size.cx = measureItemStruct.itemWidth;
                m_size.cy = measureItemStruct.itemHeight;
            }
        }
    }
    else if (IsSeparator()) // 不是自绘需要更新分割线尺寸
    {
        m_size.cx = DEFAULT_MIN_ITEM_WIDTH;
        m_size.cy = 1;
    }
    else
    {
        SIZE szSize = { 0, 0 };
        ::GetTextExtentPoint32A(hdc, m_strTitle.c_str(), (int)m_strTitle.size(), &szSize);
        m_size.cx = szSize.cx + GetMenuCheckAreaWidth() + MENU_TRAILING_PAD;
        m_size.cy = DEFAULT_ITEM_HEIGHT;
    }
    return m_size;
}

bool SMenuItem::IsOwnerDraw() const
{
    return m_uMenuFlag & MF_OWNERDRAW;
}

bool SMenuItem::IsSeparator() const
{
    return m_uMenuFlag & MF_SEPARATOR;
}

bool SMenuItem::IsPopup() const
{
    return m_uMenuFlag & MF_POPUP;
}

void SMenuItem::SetPopup(bool bPopup)
{
    m_uMenuFlag = bPopup ? (m_uMenuFlag | MF_POPUP) : (m_uMenuFlag & (~MF_POPUP));
}

void SMenuItem::OnSubMenuHided(BOOL bUncheckItem)
{
    m_pOwnerMenu->OnSubMenuHided(bUncheckItem);
}

void SMenuItem::SetMenuFlag(UINT uFlag)
{
    m_uMenuFlag = uFlag & (~MF_BYPOSITION);
}

void SMenuItem::ModifyMenuFlag(UINT uFlag)
{
    m_uMenuFlag |= uFlag;
}

WCHAR SMenuItem::GetHotKey() const
{
    return m_cHotKey;
}

void SMenuItem::SetText(LPCSTR pszTitle)
{
    if (pszTitle != nullptr)
        m_strTitle = pszTitle;
}

bool SMenuItem::IsEnable() const
{
    // 低两位
    return (m_uMenuFlag & MFS_GRAYED) == MF_ENABLED;
}

void SMenuItem::SetSelect(bool bSel)
{
    m_uMenuFlag = bSel ? (m_uMenuFlag | MF_HILITE) : (m_uMenuFlag & (~MF_HILITE));
}

void SMenuItem::SetCheck(bool bCheck)
{
    m_uMenuFlag = bCheck ? (m_uMenuFlag | MF_CHECKED) : (m_uMenuFlag & (~MF_CHECKED));
}

UINT SMenuItem::GetDrawState() const
{
    UINT state = 0;

    if (m_uMenuFlag & MF_HILITE)
        state |= ODS_HOTLIGHT | ODS_SELECTED;
    if (m_uMenuFlag & MF_CHECKED)
        state |= ODS_CHECKED;
    if (!IsEnable())
        state |= ODS_GRAYED | ODS_DISABLED;
    return state;
}

CMenu *SMenuItem::GetOwnerMenu()
{
    return m_pOwnerMenu;
}

CMenu *SMenuItem::GetSubMenu()
{
    return m_pSubMenu.get();
}

//////////////////////////////////////////////////////////////////////////
CMenu::CMenu(SMenuItem *pParent __attribute__((unused)))
    : m_dwContextHelpId(0)
    , m_bMenuInitialized(FALSE)
    /* SOUI 的 SMenu 用 GetMenuInfo(MIM_MENUDATA) 判断一个弹出菜单上是否已经
     * 挂了 SMenuAttr：这里不初始化时是堆上的随机值，它会被当成有效指针跳过
     * 挂接，菜单销毁阶段再对随机值 Release 直接崩溃（换肤菜单的二级弹窗
     * 就是由 CreatePopupMenu 现场创建的）。 */
    , m_dwMenuData(0)
    , m_hbrBack(nullptr)
    , m_dwMenuStyle(0)
{
}

CMenu::~CMenu(void)
{
    DestroyMenu();
}

int CMenu::GetNextMenuItem(int iItem, BOOL bForword)
{
    int count = (int)m_lsMenuItem.size();
    if (count <= 0)
        return -1;
    int step = bForword ? 1 : -1;
    int cur = iItem;
    if (cur < 0 || cur >= count)
        cur = bForword ? -1 : count;
    /* 菜单项是否可用看低两位（MF_ENABLED=0，MF_GRAYED/MF_DISABLED 均不可用），
     * 同时跳过分隔线——旧实现只判断 MF_DISABLED，键盘会停在 MF_GRAYED 项或
     * 分隔线上，回车后选中空菜单项。 */
    for (int n = 0; n < count; n++)
    {
        cur += step;
        if (cur < 0 || cur >= count)
            break;
        const SMenuItem &item = m_lsMenuItem[cur];
        if (item.IsEnable() && !item.IsSeparator())
            return cur;
    }
    return -1;
}

int CMenu::GetScrollArrowHeight() const
{
    SIZE sz = GetMenuCheckMarkSize();
    int h = sz.cy > 0 ? sz.cy : MENU_CHECK_BASE_SIZE;
    if (h < 12)
        h = 12;
    return h;
}

int CMenu::GetMaxScrollOffset() const
{
    int maxOffset = m_iTotalHeight - m_iContentHeight;
    return maxOffset > 0 ? maxOffset : 0;
}

void CMenu::SetScrollOffset(int iOffset, bool bInvalidate)
{
    int maxOffset = GetMaxScrollOffset();
    if (iOffset < 0)
        iOffset = 0;
    else if (iOffset > maxOffset)
        iOffset = maxOffset;
    if (iOffset == m_iScrollOffset)
        return;
    m_iScrollOffset = iOffset;
    if (bInvalidate)
        InvalidateScrollArea();
}

void CMenu::InvalidateScrollArea()
{
    if (::IsWindow(m_hWnd))
        ::InvalidateRect(m_hWnd, nullptr, FALSE);
}

void CMenu::EnsureItemVisible(int iItem)
{
    if (!m_bScrollable)
        return;
    if (iItem < 0 || iItem >= (int)m_lsMenuItem.size())
        return;
    int top = 0;
    for (int i = 0; i < iItem; i++)
        top += m_lsMenuItem[i].m_size.cy;
    int bottom = top + m_lsMenuItem[iItem].m_size.cy;
    int offset = m_iScrollOffset;
    if (top < offset)
    {
        offset = top;
    }
    else if (bottom > offset + m_iContentHeight)
    {
        offset = bottom - m_iContentHeight;
        if (offset > top)
            offset = top; // 菜单项比内容区还高时优先显示顶部
    }
    SetScrollOffset(offset);
}

BOOL CMenu::ScrollItems(int nItems)
{
    if (!m_bScrollable || nItems == 0)
        return FALSE;
    int offset = m_iScrollOffset;
    int maxOffset = GetMaxScrollOffset();
    if (nItems > 0)
    {
        for (int step = 0; step < nItems; step++)
        {
            int itemTop = 0;
            int nextTop = -1;
            for (size_t i = 0; i < m_lsMenuItem.size(); i++)
            {
                if (itemTop > offset)
                {
                    nextTop = itemTop;
                    break;
                }
                itemTop += m_lsMenuItem[i].m_size.cy;
            }
            if (nextTop < 0 || nextTop >= maxOffset)
            {
                offset = maxOffset;
                break;
            }
            offset = nextTop;
        }
    }
    else
    {
        for (int step = 0; step < -nItems; step++)
        {
            if (offset <= 0)
            {
                offset = 0;
                break;
            }
            int itemTop = 0;
            int prevTop = 0;
            for (size_t i = 0; i < m_lsMenuItem.size(); i++)
            {
                if (itemTop >= offset)
                    break;
                prevTop = itemTop;
                itemTop += m_lsMenuItem[i].m_size.cy;
            }
            offset = prevTop;
        }
    }
    if (offset == m_iScrollOffset)
        return FALSE;
    if (m_iSelItem != -1)
    {
        SMenuItem *pSel = GetMenuItem(m_iSelItem);
        if (pSel && pSel->GetSubMenu() && ::IsWindowVisible(pSel->GetSubMenu()->m_hWnd))
            HideSubMenu();
    }
    SetScrollOffset(offset);
    return TRUE;
}

BOOL CMenu::ScrollPage(int nDir)
{
    if (!m_bScrollable || nDir == 0)
        return FALSE;
    int offset = m_iScrollOffset + nDir * m_iContentHeight;
    int maxOffset = GetMaxScrollOffset();
    if (offset < 0)
        offset = 0;
    else if (offset > maxOffset)
        offset = maxOffset;
    if (offset == m_iScrollOffset)
        return FALSE;
    HideSubMenu();
    SetScrollOffset(offset);
    return TRUE;
}

int CMenu::HitTestScrollArrow(POINT pt) const
{
    if (!m_bScrollable)
        return 0;
    RECT rc;
    if (!GetClientRect(m_hWnd, &rc))
        return 0;
    if (pt.x < rc.left || pt.x >= rc.right)
        return 0;
    if (pt.y >= rc.top && pt.y < rc.top + m_iScrollArrowH)
        return -1;
    if (pt.y >= rc.bottom - m_iScrollArrowH && pt.y < rc.bottom)
        return 1;
    return 0;
}

void CMenu::StopScrollRepeat()
{
    if (::IsWindow(m_hWnd))
        ::KillTimer(m_hWnd, TIMERID_MENU_SCROLL);
    m_iScrollArrowPressed = 0;
}

void CMenu::StartScrollRepeat(int dir)
{
    StopScrollRepeat();
    if (!m_bScrollable || dir == 0)
        return;
    m_iScrollArrowPressed = dir;
    m_iHoverArrow = dir;
    ::SetTimer(m_hWnd, TIMERID_MENU_SCROLL, TIMESPAN_SCROLL_DELAY, NULL);
}

#define RGB_MENU_BK          RGB(240, 240, 240) // menu background color
#define RGB_MENU_SEL_BK      RGB(0, 120, 215)   // menu selected background color
#define RGB_MENU_HOTLIGHT_BK RGB(220, 220, 220) // menu hotlight background color
#define RGB_MENU_LIGHT_TEXT  RGB(0, 0, 0)       // menu text color
#define RGB_MENU_GRAY_TEXT   RGB(128, 128, 128) // menu gray text color
#define RGB_MENU_CHECKBOX    RGB(0, 120, 215)   // menu checkbox color
#define RGB_MENU_CHECKBOX2   RGB(0, 90, 165)    // menu checkbox2 color
#define RGB_MENU_POPUP       RGB(240, 240, 240) // menu popup color
#define RGB_MENU_SEPARATOR   RGB(200, 200, 200) // menu separator color

void CMenu::DrawScrollArrow(HDC hdc, const RECT &rc, bool bUp, bool bEnabled)
{
    COLORREF crArrow = bEnabled ? RGB_MENU_LIGHT_TEXT : RGB_MENU_GRAY_TEXT;
    HBRUSH br = CreateSolidBrush(crArrow);
    HPEN pen = CreatePen(PS_SOLID, 1, crArrow);
    HGDIOBJ oldBr = SelectObject(hdc, br);
    HGDIOBJ oldPen = SelectObject(hdc, pen);

    const SIZE checkSize = GetMenuCheckMarkSize();
    int arrowW = MulDiv(10, checkSize.cx, MENU_CHECK_BASE_SIZE);
    int arrowH = MulDiv(5, checkSize.cy, MENU_CHECK_BASE_SIZE);
    if (arrowW < 4)
        arrowW = 4;
    if (arrowH < 2)
        arrowH = 2;
    int cx = (rc.left + rc.right) / 2;
    int cy = (rc.top + rc.bottom) / 2;
    POINT pt[3];
    if (bUp)
    {
        pt[0].x = cx;
        pt[0].y = cy - arrowH / 2;
        pt[1].x = cx + arrowW / 2;
        pt[1].y = cy + arrowH / 2;
        pt[2].x = cx - arrowW / 2;
        pt[2].y = cy + arrowH / 2;
    }
    else
    {
        pt[0].x = cx;
        pt[0].y = cy + arrowH / 2;
        pt[1].x = cx + arrowW / 2;
        pt[1].y = cy - arrowH / 2;
        pt[2].x = cx - arrowW / 2;
        pt[2].y = cy - arrowH / 2;
    }
    Polygon(hdc, pt, 3);

    if (oldBr)
        SelectObject(hdc, oldBr);
    if (oldPen)
        SelectObject(hdc, oldPen);
    DeleteObject(br);
    DeleteObject(pen);
}

void CMenu::DrawItemLoop(HDC memdc, RECT clentRc)
{
    const SIZE checkSize = GetMenuCheckMarkSize();
    const int checkArea = checkSize.cx + MENU_CHECK_TO_TEXT_GAP;

    /* 内容区限制在滚动箭头之间；超出内容区的菜单项既不绘制也不触发
     * owner-draw 通知，避免长菜单在屏幕外做无用渲染。 */
    RECT rcContent;
    if (m_bScrollable)
    {
        rcContent.left = clentRc.left;
        rcContent.right = clentRc.right;
        rcContent.top = clentRc.top + m_iScrollArrowH;
        rcContent.bottom = rcContent.top + m_iContentHeight;
    }
    else
    {
        rcContent = clentRc;
    }

    int saved = SaveDC(memdc);
    SetBkMode(memdc, TRANSPARENT);
    IntersectClipRect(memdc, rcContent.left, rcContent.top, rcContent.right, rcContent.bottom);

    HPEN Pen = CreatePen(PS_SOLID, 2, RGB_MENU_CHECKBOX);
    HBRUSH Brush = CreateSolidBrush(RGB_MENU_POPUP);
    HBRUSH GrayBrush = CreateSolidBrush(RGB_MENU_GRAY_TEXT);
    HGDIOBJ oldPen = SelectObject(memdc, Pen);
    HGDIOBJ oldBrushSel = SelectObject(memdc, Brush);

    int drawY = rcContent.top - m_iScrollOffset;
    for (const auto &ite : m_lsMenuItem)
    {
        const int itemH = ite.m_size.cy;
        RECT rc{ clentRc.left, drawY, clentRc.right, drawY + itemH };
        drawY += itemH;
        if (rc.bottom <= rcContent.top || rc.top >= rcContent.bottom)
            continue;

        if (!ite.IsOwnerDraw())
        {
            if (ite.IsSeparator())
            {
                HBRUSH hbr = CreateSolidBrush(RGB_MENU_SEPARATOR);
                FillRect(memdc, &rc, hbr);
                DeleteObject(hbr);
                continue;
            }
            const char *txt = ite.m_strTitle.c_str();
            UINT state = ite.GetDrawState();

            if (ite.IsEnable() && (state & (ODS_HOTLIGHT | ODS_SELECTED)))
            {
                HBRUSH hbr = CreateSolidBrush(state & ODS_SELECTED ? RGB_MENU_SEL_BK : RGB_MENU_HOTLIGHT_BK);
                FillRect(memdc, &rc, hbr);
                DeleteObject(hbr);
            }

            BOOL bChecked = state & ODS_CHECKED;
            BOOL bRadio = ite.m_uMenuFlag & MFT_RADIOCHECK;

            COLORREF colorText = state & ODS_GRAYED ? RGB_MENU_GRAY_TEXT : RGB_MENU_LIGHT_TEXT;
            SetTextColor(memdc, colorText);
            HGDIOBJ oldBrush = nullptr;
            if (state & ODS_GRAYED)
            {
                oldBrush = SelectObject(memdc, GrayBrush);
            }
            if (bChecked)
            {
                int itemHeigth = rc.bottom - rc.top;
                int x0 = rc.left + MulDiv(7, checkSize.cx, MENU_CHECK_BASE_SIZE);
                int x1 = rc.left + MulDiv(10, checkSize.cx, MENU_CHECK_BASE_SIZE);
                int dy1 = MulDiv(3, checkSize.cy, MENU_CHECK_BASE_SIZE);
                int dy2 = MulDiv(4, checkSize.cy, MENU_CHECK_BASE_SIZE);
                POINT ptCheckOk[3] = {
                    { x0, rc.top + itemHeigth / 2 },
                    { x1, rc.top + itemHeigth / 2 + dy1 },
                    { rc.left + checkSize.cx, rc.top + itemHeigth / 2 - dy2 },
                };
                for (int i = 0; i < 2; i++)
                {
                    MoveToEx(memdc, ptCheckOk[i].x, ptCheckOk[i].y, nullptr);
                    LineTo(memdc, ptCheckOk[i + 1].x, ptCheckOk[i + 1].y);
                }
            }
            else if (bRadio)
            {
                // R1外圆半径R2 内圆半径
                int R1 = MulDiv(6, checkSize.cy, MENU_CHECK_BASE_SIZE), R2 = MulDiv(3, checkSize.cy, MENU_CHECK_BASE_SIZE);
                // 圆心
                POINT centerPoint = { rc.left + MulDiv(6, checkSize.cx, MENU_CHECK_BASE_SIZE) + R1, rc.top + (rc.bottom - rc.top) / 2 };
                HGDIOBJ BackUpBrush = SelectObject(memdc, GetStockObject(NULL_BRUSH));
                Ellipse(memdc, centerPoint.x - R2, centerPoint.y - R2, centerPoint.x + R2, centerPoint.y + R2);

                HPEN Pen2 = CreatePen(PS_SOLID, 2, RGB_MENU_CHECKBOX2);
                HGDIOBJ BackUpPen = SelectObject(memdc, Pen2);
                Ellipse(memdc, centerPoint.x - R1, centerPoint.y - R1, centerPoint.x + R1, centerPoint.y + R1);
                if (BackUpPen)
                    SelectObject(memdc, BackUpPen);
                if (BackUpBrush)
                    SelectObject(memdc, BackUpBrush);
                DeleteObject(Pen2);
            }
            // 菜单文本约定 "标题\t快捷键"，与 SOUI 的 SMenuExItem::OnPaint 保持一致：
            // 标题和快捷键分成两段绘制，快捷键右对齐并预留右边距，避免贴住箭头或边缘。
            int nRightPad = MENU_TRAILING_PAD / 2;
            RECT rcText = { rc.left + checkArea, rc.top, rc.right - nRightPad, rc.bottom };
            const char *pTab = strrchr(txt, '\t');
            if (pTab)
            {
                std::string strTitle(txt, (size_t)(pTab - txt));
                RECT rcKey = rcText;
                rcKey.right -= nRightPad;
                DrawTextA(memdc, strTitle.c_str(), -1, &rcText, DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_END_ELLIPSIS);
                DrawTextA(memdc, pTab + 1, -1, &rcKey, DT_SINGLELINE | DT_VCENTER | DT_RIGHT | DT_END_ELLIPSIS);
            }
            else
            {
                DrawTextA(memdc, txt, -1, &rcText, DT_SINGLELINE | DT_VCENTER);
            }

            if (oldBrush)
                SelectObject(memdc, oldBrush);
        }
        else
        {
            /* 菜单已结束（s_MenuData 被释放）之后窗口仍可能收到一次 drawRect：
             * cocoa 的重绘是异步的，菜单关闭动画/图层提交晚于 EndMenu。此时没有
             * 运行数据，直接跳过 owner-draw 通知，否则会解引用空指针崩溃。 */
            DRAWITEMSTRUCT DrawItemStruct{ ODT_MENU, ite.m_id, ite.m_id, 0, ite.GetDrawState(), m_hWnd, memdc, rc, (ULONG_PTR)ite.m_data };
            if (s_MenuData && ::IsWindow(s_MenuData->GetOwner()))
                ::SendMessage(s_MenuData->GetOwner(), WM_DRAWITEM, 0, (LPARAM)&DrawItemStruct);
        }
        if (ite.IsPopup())
        {
            // 子菜单箭头按 DPI 缩放，并以实际菜单项高度垂直居中（大小与复选标记
            // 同一基准 MENU_CHECK_BASE_SIZE）。
            const int arrowW = MulDiv(4, checkSize.cx, MENU_CHECK_BASE_SIZE);
            const int arrowH = MulDiv(6, checkSize.cy, MENU_CHECK_BASE_SIZE);
            const int arrowRight = MulDiv(10, checkSize.cx, MENU_CHECK_BASE_SIZE);
            const int itemH2 = rc.bottom - rc.top;
            POINT pt[3] = {};
            pt[0].x = rc.right - arrowRight;
            pt[0].y = rc.top + (itemH2 - arrowH) / 2;
            pt[1].x = pt[0].x + arrowW;
            pt[1].y = rc.top + itemH2 / 2;
            pt[2].x = pt[0].x;
            pt[2].y = pt[0].y + arrowH;
            Polygon(memdc, pt, 3);
        }
    }

    if (oldBrushSel)
        SelectObject(memdc, oldBrushSel);
    if (oldPen)
        SelectObject(memdc, oldPen);
    RestoreDC(memdc, saved);
    DeleteObject(Pen);
    DeleteObject(Brush);
    DeleteObject(GrayBrush);

    if (m_bScrollable)
    {
        int arrowH = m_iScrollArrowH;
        RECT rcUp = { clentRc.left, clentRc.top, clentRc.right, clentRc.top + arrowH };
        RECT rcDown = { clentRc.left, clentRc.bottom - arrowH, clentRc.right, clentRc.bottom };
        int maxOffset = GetMaxScrollOffset();
        bool bUpEnabled = m_iScrollOffset > 0;
        bool bDownEnabled = m_iScrollOffset < maxOffset;
        if (bUpEnabled && (m_iHoverArrow == -1 || m_iScrollArrowPressed == -1))
        {
            HBRUSH hbr = CreateSolidBrush(RGB_MENU_HOTLIGHT_BK);
            FillRect(memdc, &rcUp, hbr);
            DeleteObject(hbr);
        }
        if (bDownEnabled && (m_iHoverArrow == 1 || m_iScrollArrowPressed == 1))
        {
            HBRUSH hbr = CreateSolidBrush(RGB_MENU_HOTLIGHT_BK);
            FillRect(memdc, &rcDown, hbr);
            DeleteObject(hbr);
        }
        DrawScrollArrow(memdc, rcUp, true, bUpEnabled);
        DrawScrollArrow(memdc, rcDown, false, bDownEnabled);
    }
}

bool CMenu::ContainsMenu(CMenu *pTarget)
{
    if (this == pTarget)
        return true;
    for (auto &item : m_lsMenuItem)
    {
        CMenu *pSub = item.GetSubMenu();
        if (pSub && pSub->ContainsMenu(pTarget))
            return true;
    }
    return false;
}

bool CMenu::ResolveSubMenu(UINT_PTR hSubMenu, CMenu *&pSubMenu) const
{
    HMENU hMenu = (HMENU)hSubMenu;
    if (!hMenu || !::IsMenu(hMenu))
        return false;
    CMenu *pMenu = (CMenu *)::GetWindowLongPtr((HWND)hMenu, GWL_OPAQUE);
    if (!pMenu)
        return false;
    /* 把菜单自身或祖先挂成自己的子菜单会让 shared_ptr 自持有、遍历递归死循环。 */
    if (pMenu == this || pMenu->ContainsMenu(const_cast<CMenu *>(this)))
        return false;
    pSubMenu = pMenu;
    return true;
}

SMenuItem *CMenu::InsertItemInternal(UINT uPos, UINT uFlag, UINT_PTR uIDNewItem, LPCSTR lpString, LPCSTR lpData)
{
    CMenu *pSubMenu = nullptr;
    if (uFlag & MF_POPUP)
    {
        if (!ResolveSubMenu(uIDNewItem, pSubMenu))
            return nullptr;
    }

    std::vector<SMenuItem>::iterator ite = m_lsMenuItem.end();
    if (uFlag & MF_BYPOSITION)
    {
        if (uPos < m_lsMenuItem.size())
            ite = m_lsMenuItem.begin() + uPos;
    }
    else
    {
        for (auto it = m_lsMenuItem.begin(); it != m_lsMenuItem.end(); ++it)
        {
            if (it->m_id == uPos)
            {
                ite = it;
                break;
            }
        }
    }

    SMenuItem item(this);
    item.m_id = (UINT)uIDNewItem;
    item.SetMenuFlag(uFlag);
    if (lpData && (uFlag & (MF_BITMAP | MF_OWNERDRAW)))
        item.m_data = lpData;
    if (lpString && !(uFlag & (MF_BITMAP | MF_OWNERDRAW)))
        item.m_strTitle = lpString;
    if (uFlag & MF_POPUP)
    {
        item.m_pSubMenu.reset(pSubMenu);
        pSubMenu->SetParent(this);
    }
    auto iteItem = m_lsMenuItem.insert(ite, item);
    return &(*iteItem);
}

BOOL CMenu::InsertMenu(UINT uPos, UINT uFlag, UINT_PTR uIDNewItem, LPCSTR lpNewItem)
{
    LPCSTR lpString = lpNewItem;
    LPCSTR lpData = nullptr;
    if (uFlag & (MF_BITMAP | MF_OWNERDRAW))
    {
        lpString = nullptr;
        lpData = lpNewItem;
    }
    return InsertItemInternal(uPos, uFlag, uIDNewItem, lpString, lpData) != nullptr;
}

BOOL CMenu::SetMenuItemInfo(UINT item, UINT fByPosition, LPCMENUITEMINFOA lpmi)
{
    if (!lpmi)
        return FALSE;
    SMenuItem *pItem = nullptr;
    if (!fByPosition)
    {
        pItem = FindItem(item);
    }
    else if (item < m_lsMenuItem.size())
        pItem = &m_lsMenuItem[item];
    if (!pItem)
        return FALSE;

    /* Win32 的 MENUITEMINFO 按 fMask 逐字段更新；fType/fState 是独立位域，
     * 必须按掩码替换而不是原样 OR 进去（原实现 OR 后无法清除状态/类型位）。 */
    if (lpmi->fMask & (MIIM_FTYPE | MIIM_TYPE))
    {
        UINT uPreserve = pItem->m_uMenuFlag & MF_POPUP;
        pItem->m_uMenuFlag = (pItem->m_uMenuFlag & ~(MENU_TYPE_MASK | MF_POPUP)) | (lpmi->fType & MENU_TYPE_MASK) | uPreserve;
    }
    if (lpmi->fMask & MIIM_STATE)
    {
        pItem->m_uMenuFlag = (pItem->m_uMenuFlag & ~MENU_STATE_MASK) | (lpmi->fState & MENU_STATE_MASK);
    }
    if (lpmi->fMask & MIIM_ID)
    {
        pItem->m_id = lpmi->wID;
    }
    if (lpmi->fMask & (MIIM_STRING | MIIM_TYPE))
    {
        bool bRaw = (lpmi->fMask & MIIM_TYPE) && (lpmi->fType & (MF_BITMAP | MF_OWNERDRAW));
        if (bRaw)
        {
            pItem->m_data = lpmi->dwTypeData;
        }
        else if (lpmi->dwTypeData)
        {
            size_t len = strlen(lpmi->dwTypeData);
            if (lpmi->cch > 0 && lpmi->cch < len)
                len = lpmi->cch;
            pItem->m_strTitle.assign(lpmi->dwTypeData, len);
        }
        else if (lpmi->fMask & (MIIM_STRING | MIIM_TYPE))
        {
            pItem->m_strTitle.clear();
        }
    }
    if (lpmi->fMask & MIIM_SUBMENU)
    {
        if (lpmi->hSubMenu)
        {
            CMenu *pSubMenu = nullptr;
            if (!ResolveSubMenu((UINT_PTR)lpmi->hSubMenu, pSubMenu))
                return FALSE;
            if (pItem->m_pSubMenu.get() != pSubMenu)
                pItem->m_pSubMenu.reset(pSubMenu);
            pItem->SetPopup(true);
            pSubMenu->SetParent(this);
        }
        else
        {
            pItem->m_pSubMenu.reset();
            pItem->SetPopup(false);
        }
    }
    if (lpmi->fMask & MIIM_DATA)
    {
        pItem->m_data = (LPCSTR)lpmi->dwItemData;
    }
    if (::IsWindow(m_hWnd) && ::IsWindowVisible(m_hWnd))
        InvalidateScrollArea();
    return TRUE;
}

BOOL CMenu::GetMenuItemInfo(UINT item, UINT fByPosition, LPCMENUITEMINFOA lpmi)
{
    if (!_IsGoodcbSizePtr(lpmi))
        return FALSE;
    SMenuItem *pItem = nullptr;
    if (!fByPosition)
    {
        pItem = FindItem(item);
    }
    else if (item < m_lsMenuItem.size())
    {
        pItem = &m_lsMenuItem[item];
    }
    if (!pItem)
        return FALSE;

    if (lpmi->fMask & (MIIM_FTYPE | MIIM_TYPE))
    {
        if (pItem->IsSeparator())
        {
            lpmi->fType = MFT_SEPARATOR;
        }
        else
        {
            lpmi->fType = pItem->m_uMenuFlag & (MF_BITMAP | MF_MENUBARBREAK | MF_MENUBREAK | MF_OWNERDRAW | MFT_RADIOCHECK);
        }
    }
    if (lpmi->fMask & MIIM_STATE)
    {
        lpmi->fState = pItem->m_uMenuFlag & MENU_STATE_MASK;
    }
    if (lpmi->fMask & MIIM_ID)
    {
        lpmi->wID = pItem->m_id;
    }
    BOOL bRet = TRUE;
    bool bRaw = pItem->IsOwnerDraw() || (pItem->m_uMenuFlag & MF_BITMAP) != 0;
    bool bNeedString = (lpmi->fMask & MIIM_STRING) != 0 || ((lpmi->fMask & MIIM_TYPE) != 0 && !bRaw && !pItem->IsSeparator());
    if (bNeedString)
    {
        size_t len = pItem->m_strTitle.size();
        if (!lpmi->dwTypeData || lpmi->cch < len + 1)
        {
            lpmi->cch = (UINT)(len + 1);
            bRet = FALSE;
        }
        else
        {
            lpmi->cch = (UINT)len;
            memcpy(lpmi->dwTypeData, pItem->m_strTitle.c_str(), len + 1);
        }
    }
    if (lpmi->fMask & MIIM_SUBMENU)
    {
        CMenu *subMenu = pItem->GetSubMenu();
        lpmi->hSubMenu = subMenu ? subMenu->GetHMenu() : 0;
    }
    if (lpmi->fMask & MIIM_DATA)
    {
        lpmi->dwItemData = (ULONG_PTR)pItem->m_data;
    }
    if (lpmi->fMask & MIIM_CHECKMARKS)
    {
        lpmi->hbmpChecked = 0;
        lpmi->hbmpUnchecked = 0;
    }
    if (lpmi->fMask & MIIM_BITMAP)
    {
        lpmi->hbmpItem = 0;
    }
    return bRet;
}

BOOL CMenu::EnableMenuItem(UINT uIDEnableItem, UINT uEnable)
{
    SMenuItem *item = FindItem(uIDEnableItem, uEnable);
    if (item)
    {
        UINT lastState = item->m_uMenuFlag & MFS_GRAYED;
        /* 低两位是启用状态：MF_ENABLED=0 必须真正清除 MF_GRAYED/MF_DISABLED，
         * 旧实现用 ModifyMenuFlag (|=) 永远无法把灰置项恢复可用。 */
        item->m_uMenuFlag = (item->m_uMenuFlag & ~MFS_GRAYED) | (uEnable & MFS_GRAYED);
        return lastState;
    }
    return -1;
}

BOOL CMenu::GetMenuInfo(LPMENUINFO lpMenuInfo)
{
    if (!_IsGoodcbSizePtr(lpMenuInfo))
        return FALSE;
    if (lpMenuInfo->fMask & MIM_MAXHEIGHT)
        lpMenuInfo->cyMax = (UINT)m_cyMax;
    if (lpMenuInfo->fMask & MIM_BACKGROUND)
        lpMenuInfo->hbrBack = m_hbrBack;
    if (lpMenuInfo->fMask & MIM_HELPID)
        lpMenuInfo->dwContextHelpID = m_dwContextHelpId;
    if (lpMenuInfo->fMask & MIM_MENUDATA)
        lpMenuInfo->dwMenuData = m_dwMenuData;
    if (lpMenuInfo->fMask & MIM_STYLE)
        lpMenuInfo->dwStyle = m_dwMenuStyle;
    return TRUE;
}

BOOL CMenu::SetMenuInfo(LPCMENUINFO lpMenuInfo)
{
    if (!_IsGoodcbSizePtr(lpMenuInfo))
        return FALSE;
    if (lpMenuInfo->fMask & MIM_MAXHEIGHT)
        m_cyMax = (int)lpMenuInfo->cyMax;
    if (lpMenuInfo->fMask & MIM_BACKGROUND)
        m_hbrBack = lpMenuInfo->hbrBack;
    if (lpMenuInfo->fMask & MIM_HELPID)
        m_dwContextHelpId = lpMenuInfo->dwContextHelpID;
    if (lpMenuInfo->fMask & MIM_MENUDATA)
        m_dwMenuData = lpMenuInfo->dwMenuData;
    if (lpMenuInfo->fMask & MIM_STYLE)
        m_dwMenuStyle = lpMenuInfo->dwStyle;
    return TRUE;
}

SIZE CMenu::CalcMenuSize()
{
    SIZE size{ DEFAULT_MIN_ITEM_WIDTH, 0 };
    HDC hdc = GetDC(m_hWnd);
    for (int i = 0; i < (int)m_lsMenuItem.size(); i++)
    {
        SIZE itemSize = m_lsMenuItem[i].GetItemSize(hdc);
        size.cx = std::max(itemSize.cx, size.cx);
        size.cy += itemSize.cy;
    }
    ReleaseDC(m_hWnd, hdc);
    return size;
}

void CMenu::InvalidateItem(int iItem)
{
    RECT rcItem;
    if (GetItemRect(iItem, &rcItem))
    {
        InvalidateRect(m_hWnd, &rcItem, TRUE);
    }
}

BOOL CMenu::GetItemRect(int iItem, RECT *prc) const
{
    if (!prc || iItem < 0 || iItem >= (int)m_lsMenuItem.size())
        return FALSE;
    if (!GetClientRect(m_hWnd, prc))
        return FALSE;

    int top = GetContentTop() - m_iScrollOffset;
    for (int i = 0; i < iItem; i++)
    {
        top += m_lsMenuItem[i].m_size.cy;
    }
    prc->top = top;
    prc->bottom = top + m_lsMenuItem[iItem].m_size.cy;
    return TRUE;
}

int CMenu::Pos2Item(POINT pt) const
{
    RECT rcClient;
    if (!GetClientRect(m_hWnd, &rcClient))
        return -1;
    if (pt.x < rcClient.left || pt.x >= rcClient.right)
        return -1;
    int contentTop = GetContentTop();
    if (pt.y < contentTop)
        return -1;
    if (m_bScrollable && pt.y >= contentTop + m_iContentHeight)
        return -1;
    int y = pt.y - contentTop + m_iScrollOffset;
    if (y < 0)
        return -1;
    int cy = 0;
    for (int i = 0; i < (int)m_lsMenuItem.size(); i++)
    {
        cy += m_lsMenuItem[i].m_size.cy;
        if (y < cy)
            return i;
    }
    return -1;
}

SMenuItem *CMenu::GetMenuItem(int iItem)
{
    if (iItem < 0 || iItem >= (int)m_lsMenuItem.size())
        return nullptr;
    return &m_lsMenuItem[iItem];
}

BOOL CMenu::CreateMenu()
{
    return __baseCls::CreateWindowA(WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE, WC_MENUA, "", WS_POPUP, 0, 0, 0, 0, 0, 0, nullptr);
}

UINT CMenu::GetMenuItemID(int nPos)
{
    SMenuItem *pItem = GetMenuItem(nPos, FALSE);
    if (!pItem)
        return -1;
    return pItem->m_id;
}

int CMenu::GetMenuItemCount()
{
    return (int)m_lsMenuItem.size();
}

SMenuItem *CMenu::GetMenuItem(int nID, BOOL byCmdId)
{
    if (byCmdId)
    {
        return FindItem(nID);
    }
    else
    {
        return GetMenuItem(nID);
    }
    return nullptr;
}

CMenu *CMenu::GetSubMenu(int nID, BOOL byCmdId)
{
    SMenuItem *pItem = GetMenuItem(nID, byCmdId);
    if (!pItem)
        return nullptr;
    return pItem->GetSubMenu();
}

CMenu *CMenu::GetSubMenu(int nPos)
{
    return GetSubMenu(nPos, FALSE);
}

UINT CMenu::TrackPopupMenu(UINT flag, int x, int y, HWND hOwner, LPTPMPARAMS prcRect)
{
#ifdef __ANDROID__
    return 0;
#endif //__ANDROID__
    if (!IsWindow(m_hWnd) || GetMenuItemCount() == 0)
        return 0;
    /* s_MenuData 是模态跟踪期间的运行期状态：已在跟踪时不覆盖，避免嵌套
     * TrackPopupMenu 把外层的菜单栈/owner 改坏。 */
    if (s_MenuData)
        return 0;
    s_MenuData = new SMenuRunData(hOwner);
    s_MenuData->SetExcludeRect(prcRect);

    HWND hForeground = ::GetForegroundWindow();
    ShowMenu(flag, x, y);
#if defined(__APPLE__)
    /* macOS：AppKit 不向非激活应用投递 mouseMoved（状态栏/菜单是不抢焦点
     * 的 NSNonactivatingPanel），只靠消息循环菜单项不会 hover；用户点到
     * 其它应用时本进程也收不到消息。跟踪期间由平台层补发鼠标移动并在
     * 点击外部时投递 WM_CANCELMODE。 */
    swinxBeginMenuTracking(m_hWnd);
#endif
    /* 菜单不抢焦点：owner 窗口保持激活，鼠标事件按指针所在窗口直接派发，
     * 菜单循环只做模态拦截与键盘转发。定时器用于在 WaitMessage 阻塞期间
     * 周期性复查前台窗口是否仍是弹出前的 owner（macOS 另用于补发 hover）。
     * 不调用 SetCapture：捕获会把鼠标移动全送到根菜单窗口，二级菜单就
     * 收不到 WM_MOUSEMOVE，菜单项也就没有高亮。 */
    ::SetTimer(m_hWnd, TIMERID_MENU_POLL, TIMESPAN_MENU_POLL, NULL);
    RunMenu(hForeground);
    ::KillTimer(m_hWnd, TIMERID_MENU_POLL);
#if defined(__APPLE__)
    swinxEndMenuTracking(m_hWnd);
#endif
    HideMenu(FALSE);
    OnMenuEnd();

    int nRet = s_MenuData->GetCmdID();
    HWND hOwnerFinal = s_MenuData->GetOwner();

    delete s_MenuData;
    s_MenuData = nullptr;

    if (flag & TPM_RETURNCMD)
    {
        return (UINT)nRet;
    }
    if (nRet != 0 && hOwnerFinal && ::IsWindow(hOwnerFinal))
        ::SendMessage(hOwnerFinal, WM_COMMAND, MAKEWPARAM(nRet, 0), 0);
    return TRUE;
}

/* 菜单窗保持创建时的样式（WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE）：正文
 * override-redirect 才和输入法状态栏、候选窗同层，不会被它们压住；SWP_NOACTIVATE
 * 保证弹出时不激活菜单窗、不抢焦点，与 Win32 菜单行为一致（owner 窗口保持
 * 前台/活动）。鼠标交互不依赖焦点；点到菜单外由平台层转成 WM_CANCELMODE 或
 * 非菜单窗口的鼠标消息结束模态循环。 */
void CMenu::ShowMenu(UINT uFlag, int x, int y)
{
    if (!s_MenuData)
        return;
    StopScrollRepeat();
    ::KillTimer(m_hWnd, TIMERID_POPSUBMENU);
    m_iHoverArrow = 0;
    m_iWheelRemainder = 0;

    SendInitPopupMenu2Owner(0);

    SIZE szMenu = CalcMenuSize();
    int totalHeight = szMenu.cy;

    /* 菜单不能超出可用区域：先按屏幕（去掉 TPMPARAMS 排除的矩形）和
     * MIM_MAXHEIGHT 计算高度上限，超出时启用滚动并留出上下箭头区。 */
    POINT ptAnchor = { x, y };
    HMONITOR hMon = ::MonitorFromPoint(ptAnchor, MONITOR_DEFAULTTONEAREST);
    if (!hMon)
        hMon = ::MonitorFromWindow(m_hWnd, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi = {};
    mi.cbSize = sizeof(MONITORINFO);
    if (!hMon || !::GetMonitorInfo(hMon, &mi))
    {
        mi.rcMonitor.left = 0;
        mi.rcMonitor.top = 0;
        mi.rcMonitor.right = ::GetSystemMetrics(SM_CXSCREEN);
        mi.rcMonitor.bottom = ::GetSystemMetrics(SM_CYSCREEN);
        mi.rcWork = mi.rcMonitor;
    }
    RECT rcBase = (mi.rcWork.right > mi.rcWork.left && mi.rcWork.bottom > mi.rcWork.top) ? mi.rcWork : mi.rcMonitor;
    RECT rcAvail = rcBase;
    LPTPMPARAMS pExclude = s_MenuData->GetExcludeRect();
    if (pExclude && pExclude->cbSize == sizeof(TPMPARAMS))
    {
        RECT rcTmp;
        if (::SubtractRect(&rcTmp, &rcBase, &pExclude->rcExclude) && !::IsRectEmpty(&rcTmp))
            rcAvail = rcTmp;
    }
    int maxHeight = rcAvail.bottom - rcAvail.top;
    if (m_cyMax > 0 && maxHeight > m_cyMax)
        maxHeight = m_cyMax;
    if (maxHeight < 1)
        maxHeight = totalHeight > 0 ? totalHeight : 1;

    int arrowH = GetScrollArrowHeight();
    bool bScrollable = totalHeight > maxHeight;
    int contentHeight = totalHeight;
    if (bScrollable)
    {
        contentHeight = maxHeight - 2 * arrowH;
        if (contentHeight < 1)
        {
            /* 可用高度小到连两条箭头都放不下时退回整窗显示，至少保证能画出内容。 */
            bScrollable = false;
            contentHeight = maxHeight;
        }
    }
    int winHeight = bScrollable ? contentHeight + 2 * arrowH : contentHeight;
    m_bScrollable = bScrollable;
    m_iScrollArrowH = bScrollable ? arrowH : 0;
    m_iContentHeight = contentHeight;
    m_iTotalHeight = totalHeight;
    m_iScrollOffset = 0;

    if (uFlag & TPM_CENTERALIGN)
    {
        x -= szMenu.cx / 2;
    }
    else if (uFlag & TPM_RIGHTALIGN)
    {
        x -= szMenu.cx;
    }

    if (uFlag & TPM_VCENTERALIGN)
    {
        y -= winHeight / 2;
    }
    else if (uFlag & TPM_BOTTOMALIGN)
    {
        y -= winHeight;
    }

    const int subMenuOffset = 2;
    if (m_pParent)
    {
        /* 子菜单挂到父窗口右侧，放不下才翻到左侧。 */
        RECT rcParent;
        if (::GetWindowRect(m_pParent->m_hWnd, &rcParent))
        {
            x = rcParent.right + subMenuOffset;
            if (x + szMenu.cx > rcAvail.right)
                x = rcParent.left - szMenu.cx - subMenuOffset;
        }
    }
    else
    {
        if (x + szMenu.cx > rcAvail.right)
            x -= szMenu.cx;
    }
    if (x < rcAvail.left)
        x = rcAvail.left;
    if (x + szMenu.cx > rcAvail.right)
        x = rcAvail.right - szMenu.cx;
    if (x < rcAvail.left)
        x = rcAvail.left;

    if (y + winHeight > rcAvail.bottom)
    {
        if (m_pParent)
            y = rcAvail.bottom - winHeight;
        else
            y -= winHeight;
    }
    if (y < rcAvail.top)
        y = rcAvail.top;
    if (y + winHeight > rcAvail.bottom)
        y = rcAvail.bottom - winHeight;
    if (y < rcAvail.top)
        y = rcAvail.top;

    ::SetWindowPos(m_hWnd, HWND_TOPMOST, x, y, szMenu.cx, winHeight, SWP_SHOWWINDOW | SWP_NOACTIVATE);
    s_MenuData->PushMenu(this);
}

void CMenu::OnExitMenu()
{
    StopScrollRepeat();
    if (::IsWindow(m_hWnd))
        ::KillTimer(m_hWnd, TIMERID_POPSUBMENU);
    for (auto &item : m_lsMenuItem)
        item.SetSelect(false);
    m_iSelItem = -1;
    m_iHoverArrow = 0;
    m_iWheelRemainder = 0;
}

void CMenu::HideMenu(BOOL bUncheckParentItem)
{
    StopScrollRepeat();
    if (::IsWindow(m_hWnd))
        ::KillTimer(m_hWnd, TIMERID_POPSUBMENU);
    m_iHoverArrow = 0;
    m_iWheelRemainder = 0;
    if (IsWindowVisible(m_hWnd))
    {
        HideSubMenu();
        ShowWindow(m_hWnd, SW_HIDE);
        if (s_MenuData)
            s_MenuData->RemoveMenu(this);
        if (m_pParent)
        {
            m_pParent->OnSubMenuHided(bUncheckParentItem);
        }
    }
    if (m_iSelItem != -1)
    {
        SMenuItem *pItem = GetMenuItem(m_iSelItem);
        if (pItem)
            pItem->SetSelect(false);
        m_iSelItem = -1;
    }
}

void CMenu::HideSubMenu()
{
    SMenuItem *pItem = GetMenuItem(m_iSelItem);
    if (pItem && pItem->GetSubMenu())
    {
        pItem->GetSubMenu()->HideMenu(TRUE);
    }
}

int CMenu::OnMouseActivate(HWND wndTopLevel __attribute__((unused)), UINT nHitTest __attribute__((unused)), UINT message __attribute__((unused)))
{
    return MA_NOACTIVATE;
}

void CMenu::OnMenuEnd()
{
    m_bMenuInitialized = FALSE;
    for (auto &item : m_lsMenuItem)
    {
        if (item.GetSubMenu())
        {
            item.GetSubMenu()->OnMenuEnd();
        }
    }
}

void CMenu::RunMenu(HWND hRoot)
{
    BOOL bMsgQuit(FALSE);
    WPARAM wQuitCode = 0;
    HWND hCurMenu(0);
    /* 菜单弹出不激活自身、也不抢输入焦点：Win32 的 TrackPopupMenu 运行期间
     * owner 窗口仍是前台/活动窗口，菜单只负责模态拦截消息。因此以弹出前的
     * 前台窗口 hRoot 为基准：运行中前台窗口一旦变化，说明用户点了别的窗口
     * （或被别的应用拿走焦点），此时关闭菜单。点到本进程其它窗口由下面
     * WM_LBUTTONDOWN 的 hwnd 判断处理；点到其它应用/桌面在 X11 上由平台层
     * 的指针抓取转成 WM_CANCELMODE。cocoa 的 GetForegroundWindow 语义不同，
     * 外部点击由平台事件监视投递 WM_CANCELMODE。 */
    HWND hForegroundAnchor = (hRoot && ::IsWindow(hRoot)) ? hRoot : 0;

    if (s_MenuData->GetOwner())
        ::SendMessageA(s_MenuData->GetOwner(), WM_ENTERMENULOOP, 0, 0);
    for (;;)
    {

        if (s_MenuData->IsMenuExited())
        {
            break;
        }

#if !defined(__APPLE__)
        if (hForegroundAnchor)
        {
            HWND hForeground = ::GetForegroundWindow();
            if (hForeground != hForegroundAnchor)
            {
                /* 前台窗口已经变了：用户点到了菜单外面。 */
                s_MenuData->ExitMenu(0);
                break;
            }
        }
#endif
        MSG msg = {};

        for (;;)
        { // 获取菜单相关消息，抄自wine代码
            if (::PeekMessage(&msg, 0, 0, 0, FALSE))
            {
                if (!CallMsgFilter(&msg, MSGF_MENU))
                    break;
                ::PeekMessage(&msg, 0, msg.message, msg.message, TRUE);
            }
            else
            {
                ::WaitMessage();
            }
        }

        /* 菜单不持有焦点，键盘消息仍先投递到 owner/前台窗口；这里只做整体
         * 拦截（ALT 单独按下按 Windows 的约定直接退出菜单），随后再转发给
         * 最上层菜单窗口处理菜单按键。 */
        if (msg.message == WM_KEYDOWN || msg.message == WM_KEYUP || msg.message == WM_SYSKEYDOWN || msg.message == WM_SYSKEYUP)
        { // 拦截alt键
            if (msg.wParam == VK_MENU)
            { // handle alt key down, exit menu loop
                s_MenuData->ExitMenu(0);
                break;
            }
        }
        else if (msg.message == WM_CANCELMODE)
        {
            s_MenuData->ExitMenu(0);
            break;
        }
        else if (msg.message == WM_TIMER && msg.wParam == TIMERID_MENU_POLL)
        {
            /* 仅用于唤醒被 WaitMessage 阻塞的循环，好复查激活状态；
             * 菜单内的交互全部由窗口消息正常驱动。 */
            ::PeekMessage(&msg, 0, msg.message, msg.message, TRUE);
#if defined(__APPLE__)
            /* 非激活应用收不到 mouseMoved，菜单项 hover / 子菜单弹出
             * 依赖平台层按光标位置补发鼠标移动。 */
            swinxMenuPumpHover();
#endif
            continue;
        }
        else if (msg.message == WM_LBUTTONDOWN || msg.message == WM_RBUTTONDOWN || msg.message == WM_NCLBUTTONDOWN || msg.message == WM_NCRBUTTONDOWN || msg.message == WM_LBUTTONDBLCLK)
        {
            /* 点到本进程的其它窗口（状态栏、候选窗、预览窗）也算菜单外。
             * 这些窗口都是 override-redirect，不会触发上面的焦点变化。 */
            if (!s_MenuData->IsMenuWnd(msg.hwnd))
            {
                s_MenuData->ExitMenu(0);
                break;
            }
        }
        else if (msg.message == WM_QUIT)
        {
            bMsgQuit = TRUE;
            wQuitCode = msg.wParam;
        }

        // 移除消息队列中当前的消息。

        ::PeekMessage(&msg, 0, msg.message, msg.message, TRUE);

        // 拦截非菜单窗口的MouseMove消息
        if (msg.message == WM_MOUSEMOVE)
        {
            if (msg.hwnd != hCurMenu)
            {
                if (hCurMenu)
                {
                    ::SendMessage(hCurMenu, WM_MOUSELEAVE, 0, 0);
                }
                hCurMenu = msg.hwnd;
            }

            CMenu *pMenu = s_MenuData->SMenuFromHwnd(msg.hwnd);
            if (!pMenu)
            {
                hCurMenu = 0;
            }
        }

        CMenu *pMenu = s_MenuData->GetMenu();
        // 如果菜单处理了消息则不再交给窗口处理，否则可能会导致菜单递归显示。
        if (pMenu && (msg.message == WM_KEYDOWN || msg.message == WM_KEYUP || msg.message == WM_CHAR))
        { // 将键盘事件强制发送到最后一级菜单窗口，让菜单处理快速键
            ::SendMessage(pMenu->m_hWnd, msg.message, msg.wParam, msg.lParam);
        }
        else
        {
            ::TranslateMessage(&msg);
            ::DispatchMessage(&msg);
        }

        if (bMsgQuit)
        {
            break;
        }
    }
    if (bMsgQuit)
    {
        /* 模态菜单循环消费掉 WM_QUIT 后必须重新投递，否则外层消息循环
         * 永远收不到退出请求。 */
        if (!s_MenuData->IsMenuExited())
            s_MenuData->ExitMenu(0);
        ::PostQuitMessage((int)wQuitCode);
    }
    if (s_MenuData->GetOwner())
        ::SendMessageA(s_MenuData->GetOwner(), WM_EXITMENULOOP, 0, 0);
}

void CMenu::OnTimer(UINT_PTR timeID)
{
    if (timeID == TIMERID_MENU_SCROLL)
    {
        if (m_iScrollArrowPressed != 0 && ScrollItems(m_iScrollArrowPressed))
        {
            ::KillTimer(m_hWnd, TIMERID_MENU_SCROLL);
            ::SetTimer(m_hWnd, TIMERID_MENU_SCROLL, TIMESPAN_SCROLL_REPEAT, NULL);
        }
        else
        {
            ::KillTimer(m_hWnd, TIMERID_MENU_SCROLL);
            m_iScrollArrowPressed = 0;
        }
        return;
    }
    if (timeID != TIMERID_POPSUBMENU)
    {
        SetMsgHandled(FALSE);
        return;
    }
    ::KillTimer(m_hWnd, timeID);
    if (m_iSelItem != -1)
    {
        SMenuItem *pItem = GetMenuItem(m_iSelItem);
        if (pItem && pItem->IsEnable() && pItem->GetSubMenu())
            PopupSubMenu(m_iSelItem, TRUE);
    }
}

void CMenu::OnSubMenuHided(BOOL bUncheckItem)
{
    if (bUncheckItem && m_iSelItem != -1)
    {
        int oldSel = m_iSelItem;
        if (SMenuItem *pItem = GetMenuItem(oldSel))
            pItem->SetSelect(false);
        m_iSelItem = -1;
        InvalidateItem(oldSel);
        NotifyMenuSelect(-1);
    }
}

void CMenu::PopupSubMenu(int iItem, BOOL bCheckFirstItem __attribute__((unused)))
{
    SMenuItem *pItem = GetMenuItem(iItem);
    if (!pItem || !pItem->IsEnable())
        return;
    CMenu *pSubMenu = pItem->GetSubMenu();
    if (!pSubMenu)
        return;
    if (::IsWindowVisible(pSubMenu->m_hWnd))
        return;
    EnsureItemVisible(iItem);
    pSubMenu->SendInitPopupMenu2Owner(iItem);

    RECT rcWnd;
    if (!::GetWindowRect(m_hWnd, &rcWnd))
        return;
    RECT rcItem;
    if (!GetItemRect(iItem, &rcItem))
        return;
    POINT showpt;
    showpt.x = rcWnd.right;
    showpt.y = rcWnd.top + rcItem.top;
    m_iSelItem = iItem;
    pSubMenu->ShowMenu(0, showpt.x, showpt.y);
}

BOOL CMenu::SelectItem(int iItem)
{
    if (iItem == m_iSelItem)
        return TRUE;
    if (m_iSelItem != -1)
    {
        if (SMenuItem *pItem = GetMenuItem(m_iSelItem))
        {
            pItem->SetSelect(FALSE);
            InvalidateItem(m_iSelItem);
            if (CMenu *pSub = pItem->GetSubMenu())
                pSub->HideMenu(FALSE);
        }
    }
    ::KillTimer(m_hWnd, TIMERID_POPSUBMENU);
    m_iSelItem = iItem;
    if (m_iSelItem != -1)
    {
        if (SMenuItem *pItem = GetMenuItem(m_iSelItem))
        {
            pItem->SetSelect(TRUE);
            if (m_bScrollable)
                EnsureItemVisible(m_iSelItem);
            InvalidateItem(m_iSelItem);
            if (pItem->GetSubMenu())
            {
                ::SetTimer(m_hWnd, TIMERID_POPSUBMENU, TIMESPAN_PUPUPSUBMENU, nullptr);
            }
        }
        else
        {
            m_iSelItem = -1;
        }
    }
    NotifyMenuSelect(m_iSelItem);
    return TRUE;
}

void CMenu::NotifyMenuSelect(int iItem)
{
    if (!s_MenuData || !::IsWindow(s_MenuData->GetOwner()))
        return;
    WPARAM wParam;
    LPARAM lParam;
    if (iItem < 0 || iItem >= (int)m_lsMenuItem.size())
    {
        wParam = MAKEWPARAM(0xFFFF, 0xFFFF);
        lParam = 0;
    }
    else
    {
        SMenuItem &item = m_lsMenuItem[iItem];
        wParam = MAKEWPARAM(item.m_id, item.m_uMenuFlag & ~MF_BYPOSITION);
        lParam = (LPARAM)m_hWnd;
    }
    ::SendMessage(s_MenuData->GetOwner(), WM_MENUSELECT, wParam, lParam);
}

void CMenu::OnKeyDown(UINT nChar, UINT nRepCnt __attribute__((unused)), UINT nFlags __attribute__((unused)))
{
    if (!s_MenuData)
    {
        SetMsgHandled(FALSE);
        return;
    }
    switch (nChar)
    {
    case VK_UP:
    case VK_DOWN:
    {
        int nextItem = GetNextMenuItem(m_iSelItem, nChar == VK_DOWN);
        if (nextItem != -1)
        {
            SelectItem(nextItem);
        }
    }
    break;
    case VK_HOME:
    case VK_END:
    {
        int count = GetMenuItemCount();
        int nextItem = -1;
        if (nChar == VK_HOME)
        {
            for (int i = 0; i < count; i++)
            {
                SMenuItem *pItem = GetMenuItem(i);
                if (pItem && pItem->IsEnable() && !pItem->IsSeparator())
                {
                    nextItem = i;
                    break;
                }
            }
        }
        else
        {
            for (int i = count - 1; i >= 0; i--)
            {
                SMenuItem *pItem = GetMenuItem(i);
                if (pItem && pItem->IsEnable() && !pItem->IsSeparator())
                {
                    nextItem = i;
                    break;
                }
            }
        }
        if (nextItem != -1)
            SelectItem(nextItem);
    }
    break;
    case VK_PRIOR:
    case VK_NEXT:
    {
        if (ScrollPage(nChar == VK_PRIOR ? -1 : 1) && m_bScrollable)
        {
            int contentStart = m_iScrollOffset;
            int contentEnd = contentStart + m_iContentHeight;
            int y = 0;
            int target = -1;
            for (int i = 0; i < (int)m_lsMenuItem.size(); i++)
            {
                int h = m_lsMenuItem[i].m_size.cy;
                if (y + h > contentStart && y < contentEnd && m_lsMenuItem[i].IsEnable() &&
                    !m_lsMenuItem[i].IsSeparator())
                {
                    target = i;
                    break;
                }
                y += h;
            }
            if (target != -1)
                SelectItem(target);
        }
    }
    break;
    case VK_RETURN:
        if (m_iSelItem != -1)
        {
            SMenuItem *pSel = GetMenuItem(m_iSelItem);
            if (pSel && pSel->IsEnable() && !pSel->IsSeparator())
            {
                if (pSel->GetSubMenu())
                {
                    PopupSubMenu(m_iSelItem, TRUE);
                }
                else
                {
                    CMenu::EndMenu(pSel->m_id);
                }
            }
        }
        break;
    case VK_ESCAPE:
#if defined(__linux__) && !defined(__OHOS__) && !defined(__ANDROID__) && !SFR_PLATFORM
        /* 桌面 Linux 上菜单没有菜单栏语义，Esc 一次关掉整条菜单链更符合用户
         * 预期（逐级返回交给 LEFT）。其它平台保持 Windows 的逐级返回行为。 */
        s_MenuData->ExitMenu(0);
        break;
#endif
    case VK_LEFT:
        if (m_pParent)
        {
            HideMenu(FALSE);
        }
        else
        {
            s_MenuData->ExitMenu(0);
        }
        break;
    case VK_RIGHT:
        if (m_iSelItem != -1)
        {
            SMenuItem *pSel = GetMenuItem(m_iSelItem);
            if (pSel && pSel->IsEnable() && pSel->GetSubMenu())
            {
                ::KillTimer(m_hWnd, TIMERID_POPSUBMENU);
                PopupSubMenu(m_iSelItem, TRUE);
            }
        }
        break;
    default:
        SetMsgHandled(FALSE);
        break;
    }
}

void CMenu::OnPaint(HDC hdc)
{
    RECT rcWnd;
    GetClientRect(m_hWnd, &rcWnd);
    PAINTSTRUCT ps;
    hdc = BeginPaint(m_hWnd, &ps);

    int width = rcWnd.right - rcWnd.left;
    int height = rcWnd.bottom - rcWnd.top;
    if (width > 0 && height > 0)
    {
        HDC memdc = CreateCompatibleDC(hdc);
        HBITMAP bmp = CreateCompatibleBitmap(hdc, width, height);
        HGDIOBJ oldBmp = SelectObject(memdc, bmp);

        HBRUSH hbr = CreateSolidBrush(RGB_MENU_BK);
        FillRect(memdc, &rcWnd, hbr);
        DeleteObject(hbr);
        DrawItemLoop(memdc, rcWnd);
        BitBlt(hdc, rcWnd.left, rcWnd.top, width, height, memdc, 0, 0, SRCCOPY);

        SelectObject(memdc, oldBmp);
        DeleteObject(bmp);
        DeleteDC(memdc);
    }

    EndPaint(m_hWnd, &ps);
}

void CMenu::OnLButtonDown(UINT nFlags __attribute__((unused)), POINT point)
{
    if (!m_bScrollable)
        return;
    int arrow = HitTestScrollArrow(point);
    if (arrow == 0)
        return;
    int maxOffset = GetMaxScrollOffset();
    bool bCanScroll = arrow < 0 ? (m_iScrollOffset > 0) : (m_iScrollOffset < maxOffset);
    if (!bCanScroll)
        return;
    SelectItem(-1);
    m_iHoverArrow = arrow;
    ScrollItems(arrow);
    StartScrollRepeat(arrow);
    InvalidateScrollArea();
}

void CMenu::OnLButtonUp(UINT nFlags __attribute__((unused)), POINT point)
{
    if (m_iScrollArrowPressed != 0 || HitTestScrollArrow(point) != 0)
    {
        StopScrollRepeat();
        m_iHoverArrow = HitTestScrollArrow(point);
        InvalidateScrollArea();
        return;
    }
    int iItem = Pos2Item(point);
    if (iItem == -1)
        return;
    SMenuItem *pItem = GetMenuItem(iItem);
    if (!pItem || !pItem->IsEnable() || pItem->IsSeparator())
        return;
    if (pItem->GetSubMenu())
    {
        SelectItem(iItem);
        ::KillTimer(m_hWnd, TIMERID_POPSUBMENU);
        PopupSubMenu(iItem, TRUE);
    }
    else
    {
        CMenu::EndMenu(pItem->m_id);
    }
}

void CMenu::OnMouseMove(UINT nFlags __attribute__((unused)), POINT point)
{
    if (m_bScrollable)
    {
        int arrow = HitTestScrollArrow(point);
        if (arrow != 0)
        {
            if (m_iHoverArrow != arrow)
            {
                m_iHoverArrow = arrow;
                InvalidateScrollArea();
            }
            if (m_iSelItem != -1)
                SelectItem(-1);
            return;
        }
        if (m_iHoverArrow != 0)
        {
            m_iHoverArrow = 0;
            InvalidateScrollArea();
        }
    }
    int newitem = Pos2Item(point);
    SMenuItem *pItem = GetMenuItem(newitem);
    if (pItem && pItem->IsEnable() && !pItem->IsSeparator())
    {
        SelectItem(newitem);
    }
    else if (m_iSelItem != -1)
    {
        SelectItem(-1);
    }
}

void CMenu::OnMouseLeave()
{
    if (m_iScrollArrowPressed != 0)
        StopScrollRepeat();
    if (m_iHoverArrow != 0)
    {
        m_iHoverArrow = 0;
        InvalidateScrollArea();
    }
}

BOOL CMenu::OnMouseWheel(UINT nFlags __attribute__((unused)), short zDelta, POINT pt __attribute__((unused)))
{
    if (!m_bScrollable || zDelta == 0)
    {
        SetMsgHandled(FALSE);
        return FALSE;
    }
    m_iWheelRemainder += zDelta;
    BOOL bScrolled = FALSE;
    while (m_iWheelRemainder >= WHEEL_DELTA)
    {
        m_iWheelRemainder -= WHEEL_DELTA;
        bScrolled = ScrollItems(-3) || bScrolled;
    }
    while (m_iWheelRemainder <= -WHEEL_DELTA)
    {
        m_iWheelRemainder += WHEEL_DELTA;
        bScrolled = ScrollItems(3) || bScrolled;
    }
    return bScrolled;
}

void CMenu::OnDestroy()
{
    ::KillTimer(m_hWnd, TIMERID_POPSUBMENU);
    ::KillTimer(m_hWnd, TIMERID_MENU_SCROLL);
    m_iScrollArrowPressed = 0;
    m_iHoverArrow = 0;
    SetMsgHandled(FALSE);
}

BOOL CMenu::EndMenu(int nCmdId /*=0*/)
{
    if (!s_MenuData)
        return FALSE;
    s_MenuData->ExitMenu(nCmdId);
    HWND hOwner = s_MenuData->GetOwner();
    if (hOwner && ::IsWindow(hOwner))
        ::PostMessage(hOwner, WM_NULL, 0, 0);
    else
        ::PostThreadMessage(::GetCurrentThreadId(), WM_NULL, 0, 0);
    return TRUE;
}

CMenu *CMenu::GetParentItem()
{
    return m_pParent;
}
SMenuItem *CMenu::FindItem(UINT id)
{
    for (int idx = 0; idx < (int)m_lsMenuItem.size(); idx++)
    {
        if (m_lsMenuItem[idx].m_id == id)
        {
            return &m_lsMenuItem[idx];
        }
    }
    // 如果没有找到，接着查找所以子菜单项
    for (int idx = 0; idx < (int)m_lsMenuItem.size(); idx++)
    {
        if (CMenu *pChildMenu = m_lsMenuItem[idx].GetSubMenu())
        {
            SMenuItem *pRet = pChildMenu->FindItem(id);
            if (pRet)
                return pRet;
        }
    }
    return nullptr;
}

SMenuItem *CMenu::FindItem(UINT uPos, UINT uFlag)
{
    SMenuItem *pItemRef = nullptr;

    if (uFlag & MF_BYPOSITION)
    {
        if (uPos < m_lsMenuItem.size())
        {
            pItemRef = &(m_lsMenuItem[uPos]);
        }
    }
    else
    {
        pItemRef = FindItem(uPos);
    }
    return pItemRef;
}

BOOL CMenu::AppendMenu(UINT uFlags, int uIDNewItem, LPCSTR lpNewItem)
{
    return InsertMenu(-1, uFlags | MF_BYPOSITION, uIDNewItem, lpNewItem);
}

BOOL CMenu::DeleteMenu(UINT uPos, UINT uFlag)
{
    if (uFlag & MF_BYPOSITION)
    {
        if (uPos < m_lsMenuItem.size())
        {
            m_lsMenuItem.erase(m_lsMenuItem.begin() + uPos);
            return TRUE;
        }
    }
    else
    {
        for (auto ite = m_lsMenuItem.begin(); ite < m_lsMenuItem.end(); ite++)
        {
            if (ite->m_id == uPos)
            {
                m_lsMenuItem.erase(ite);
                return TRUE;
            }
        }
    }
    return FALSE;
}

BOOL CMenu::CheckMenuItem(UINT uPos, UINT uFlag)
{
    SMenuItem *pItemRef = FindItem(uPos, uFlag);
    if (!pItemRef)
        return FALSE;
    pItemRef->SetCheck(uFlag & MF_CHECKED);
    return TRUE;
}

BOOL CMenu::CheckMenuRadioItem(UINT idFirst, UINT idLast, UINT idCheck, UINT uFlags)
{
    SMenuItem *pItemRefFirst = FindItem(idFirst, uFlags);
    SMenuItem *pItemRefLast = FindItem(idLast, uFlags);
    SMenuItem *pItemRefCheck = FindItem(idCheck, uFlags);

    if (!pItemRefFirst || !pItemRefLast || !pItemRefCheck)
        return FALSE;
    for (UINT id = idFirst; id <= idLast; id++)
    {
        SMenuItem *pItem = FindItem(id, uFlags);
        if (pItem)
        {
            pItem->SetCheck(pItem == pItemRefCheck);
        }
    }
    return TRUE;
}

void CMenu::SendInitPopupMenu2Owner(int idx)
{
    if (m_bMenuInitialized || !s_MenuData)
        return;

    if (::IsWindow(s_MenuData->GetOwner()))
    {
        ::SendMessage(s_MenuData->GetOwner(), WM_INITMENUPOPUP, (WPARAM)m_hWnd, (LPARAM)idx);
    }
    m_bMenuInitialized = TRUE;
}

DWORD CMenu::GetContextHelpId() const
{
    return m_dwContextHelpId;
}

BOOL CMenu::SetContextHelpId(DWORD dwId)
{
    m_dwContextHelpId = dwId;
    return TRUE;
}

BOOL CMenu::InsertMenuItem(UINT item, UINT fByPosition, LPCMENUITEMINFOA lpmi)
{
    if (!lpmi)
        return FALSE;
    UINT uFlag = (lpmi->fMask & (MIIM_FTYPE | MIIM_TYPE)) ? lpmi->fType : 0;
    if ((lpmi->fMask & MIIM_SUBMENU) && lpmi->hSubMenu)
        uFlag |= MF_POPUP;
    if (fByPosition)
        uFlag |= MF_BYPOSITION;
    else
        uFlag |= MF_BYCOMMAND;

    LPCSTR lpString = nullptr;
    LPCSTR lpData = nullptr;
    if (lpmi->fMask & MIIM_STRING)
    {
        lpString = lpmi->dwTypeData;
    }
    else if ((lpmi->fMask & MIIM_TYPE) && lpmi->dwTypeData)
    {
        if (uFlag & (MF_BITMAP | MF_OWNERDRAW))
            lpData = lpmi->dwTypeData;
        else
            lpString = lpmi->dwTypeData;
    }

    UINT_PTR uIDNewItem = (uFlag & MF_POPUP) ? (UINT_PTR)lpmi->hSubMenu : (UINT_PTR)lpmi->wID;
    SMenuItem *pItem = InsertItemInternal(item, uFlag, uIDNewItem, lpString, lpData);
    if (!pItem)
        return FALSE;
    if (lpmi->fMask & MIIM_STATE)
        pItem->m_uMenuFlag = (pItem->m_uMenuFlag & ~MENU_STATE_MASK) | (lpmi->fState & MENU_STATE_MASK);
    if (lpmi->fMask & MIIM_DATA)
        pItem->m_data = (LPCSTR)lpmi->dwItemData;
    return TRUE;
}

void CMenu::DestroyMenu()
{
    if (::IsWindow(m_hWnd))
        ::DestroyWindow(m_hWnd);
}

BOOL CMenu::RemoveMenu(UINT uPosition, UINT uFlags)
{
    SMenuItem *pItemRef = FindItem(uPosition, uFlags);
    if (!pItemRef)
        return FALSE;
    m_lsMenuItem.erase(m_lsMenuItem.begin() + (pItemRef - m_lsMenuItem.data()));
    return TRUE;
}

BOOL CMenu::ModifyMenu(UINT uPosition, UINT uFlags, UINT_PTR uIDNewItem, LPCSTR lpNewItem)
{
    SMenuItem *pItemRef = FindItem(uPosition, uFlags);
    if (!pItemRef)
        return FALSE;
    pItemRef->m_id = uIDNewItem;
    pItemRef->SetText(lpNewItem);
    return TRUE;
}

BOOL CMenu::ModifyMenuString(UINT uPosition, UINT uFlags, LPCSTR lpItemString)
{
    SMenuItem *pItemRef = FindItem(uPosition, uFlags);
    if (!pItemRef)
        return FALSE;
    pItemRef->SetText(lpItemString);
    return TRUE;
}

//-------------------------------------------------------------------------------
HMENU WINAPI CreatePopupMenu(VOID)
{
    CMenu *pMenu = new CMenu();
    if (!pMenu->CreateMenu())
    {
        delete pMenu;
        return 0;
    }
    return pMenu->m_hWnd;
}

BOOL WINAPI DestroyMenu(HMENU hMenu)
{
    if (!IsMenu(hMenu))
        return FALSE;
    CMenu *pMenu = (CMenu *)GetWindowLongPtr(hMenu, GWL_OPAQUE);
    if (!pMenu)
        return FALSE;
    pMenu->DestroyMenu();
    delete pMenu;
    return TRUE;
}

DWORD WINAPI CheckMenuItem(HMENU hMenu, UINT uIDCheckItem, UINT uCheck)
{
    if (!IsMenu(hMenu))
        return FALSE;
    CMenu *pMenu = (CMenu *)GetWindowLongPtr(hMenu, GWL_OPAQUE);
    return pMenu->CheckMenuItem(uIDCheckItem, uCheck);
}

//-------------------------------------------------------------------------------
// Win32 语义：低字 = 默认复选标记位图宽，高字 = 高（像素）。该 API 只为兼容 16 位
// Windows 保留，MSDN 建议改用 GetSystemMetrics(SM_CXMENUCHECK/SM_CYMENUCHECK)——
// swinx 已按 SDK 编号 71/72 补上这两个度量，这里直接转发，不再自己换算 DPI。
// CMenu 的非 owner-draw 路径会自绘勾/单选圆点，owner-draw 路径则把 MF_CHECKED 转成
// ODS_CHECKED 交给上层 UI 库；SetMenuItemBitmaps 恒返回 FALSE，两条路径都没有真实
// 位图。该返回值是 CMenu 左侧复选标记槽宽度与勾/圆点尺寸的基准（见文件头的
// GetMenuCheckMarkSize / GetMenuCheckAreaWidth 与 DrawItemLoop）。
LONG WINAPI GetMenuCheckMarkDimensions(VOID)
{
    int cx = ::GetSystemMetrics(SM_CXMENUCHECK);
    int cy = ::GetSystemMetrics(SM_CYMENUCHECK);
    return MAKELONG(cx, cy);
}

BOOL WINAPI EnableMenuItem(HMENU hMenu, UINT uIDEnableItem, UINT uEnable)
{
    if (!IsMenu(hMenu))
        return -1;
    CMenu *pMenu = (CMenu *)GetWindowLongPtr(hMenu, GWL_OPAQUE);
    return pMenu->EnableMenuItem(uIDEnableItem, uEnable);
}

HMENU WINAPI GetSubMenu(HMENU hMenu, int nPos)
{
    if (!IsMenu(hMenu))
        return 0;
    CMenu *pMenu = (CMenu *)GetWindowLongPtr(hMenu, GWL_OPAQUE);
    if (pMenu)
    {
        CMenu *pSubMenu = pMenu->GetSubMenu(nPos);
        if (pSubMenu)
            return pSubMenu->m_hWnd;
    }
    return 0;
}

UINT WINAPI GetMenuItemID(HMENU hMenu, int nPos)
{
    if (!IsMenu(hMenu))
        return -1;
    CMenu *pMenu = (CMenu *)GetWindowLongPtr(hMenu, GWL_OPAQUE);
    if (pMenu)
    {
        return pMenu->GetMenuItemID(nPos);
    }
    return -1;
}

int WINAPI GetMenuItemCount(HMENU hMenu)
{
    if (!IsMenu(hMenu))
        return -1;
    CMenu *pMenu = (CMenu *)GetWindowLongPtr(hMenu, GWL_OPAQUE);
    if (pMenu)
    {
        return pMenu->GetMenuItemCount();
    }
    return -1;
}

// Win32 语义：uItem 是菜单项位置（不是命令 ID），返回屏幕坐标。hWnd 参数在
// 系统实现里只用于 NULL 时的坐标基准，swinx 的菜单项矩形始终按菜单窗口换算
// 到屏幕，因此忽略 hWnd。皮肤菜单预览（WM_MENUSELECT）依赖这个 API 定位。
BOOL WINAPI GetMenuItemRect(HWND hWnd, HMENU hMenu, UINT uItem, LPRECT lprcItem)
{
    (void)hWnd;
    if (!lprcItem || !IsMenu(hMenu))
        return FALSE;
    CMenu *pMenu = (CMenu *)GetWindowLongPtr(hMenu, GWL_OPAQUE);
    if (!pMenu)
        return FALSE;
    RECT rcItem;
    if (!pMenu->GetItemRect((int)uItem, &rcItem))
        return FALSE;
    RECT rcWnd;
    if (!GetWindowRect(pMenu->m_hWnd, &rcWnd))
        return FALSE;
    lprcItem->left = rcWnd.left + rcItem.left;
    lprcItem->top = rcWnd.top + rcItem.top;
    lprcItem->right = rcWnd.left + rcItem.right;
    lprcItem->bottom = rcWnd.top + rcItem.bottom;
    return TRUE;
}

BOOL WINAPI ModifyMenuA(HMENU hMenu, UINT uPosition, UINT uFlags, UINT_PTR uIDNewItem, LPCSTR lpNewItem)
{
    if (!IsMenu(hMenu))
        return FALSE;
    CMenu *pMenu = (CMenu *)GetWindowLongPtr(hMenu, GWL_OPAQUE);
    if (pMenu)
    {
        return pMenu->ModifyMenu(uPosition, uFlags, uIDNewItem, lpNewItem);
    }
    return FALSE;
}

BOOL WINAPI ModifyMenuW(HMENU hMenu, UINT uPosition, UINT uFlags, UINT_PTR uIDNewItem, LPCWSTR lpNewItem)
{
    if (uFlags & MFT_STRING)
    {
        std::string str;
        tostring(lpNewItem, -1, str);
        return ModifyMenuA(hMenu, uPosition, uFlags, uIDNewItem, str.c_str());
    }
    else
    {
        return ModifyMenuA(hMenu, uPosition, uFlags, uIDNewItem, (LPCSTR)lpNewItem);
    }
}

BOOL WINAPI RemoveMenu(HMENU hMenu, UINT uPosition, UINT uFlags)
{
    if (!IsMenu(hMenu))
        return FALSE;
    CMenu *pMenu = (CMenu *)GetWindowLongPtr(hMenu, GWL_OPAQUE);
    if (pMenu)
    {
        return pMenu->RemoveMenu(uPosition, uFlags);
    }
    return FALSE;
}

BOOL WINAPI DeleteMenu(HMENU hMenu, UINT uPosition, UINT uFlags)
{
    if (!IsMenu(hMenu))
        return FALSE;
    CMenu *pMenu = (CMenu *)GetWindowLongPtr(hMenu, GWL_OPAQUE);
    if (pMenu)
    {
        return pMenu->DeleteMenu(uPosition, uFlags);
    }
    return FALSE;
}

BOOL WINAPI SetMenuItemBitmaps(HMENU hMenu __attribute__((unused)), UINT uPosition __attribute__((unused)), UINT uFlags __attribute__((unused)), HBITMAP hBitmapUnchecked __attribute__((unused)), HBITMAP hBitmapChecked __attribute__((unused)))
{
    return FALSE;
}

UINT WINAPI TrackPopupMenu(HMENU hMenu, UINT uFlags, int x, int y, int nReserved __attribute__((unused)), HWND hWnd, const RECT *prcRect __attribute__((unused)))
{
    return TrackPopupMenuEx(hMenu, uFlags, x, y, hWnd, nullptr);
}

UINT WINAPI TrackPopupMenuEx(HMENU hMenu, UINT uFlags, int x, int y, HWND hWnd, LPTPMPARAMS lpTpmParams)
{
    if (!IsMenu(hMenu))
        return FALSE;
    CMenu *pMenu = (CMenu *)GetWindowLongPtr(hMenu, GWL_OPAQUE);
    if (pMenu)
    {
        return pMenu->TrackPopupMenu(uFlags, x, y, hWnd, lpTpmParams);
    }
    return 0;
}

BOOL WINAPI GetMenuInfo(HMENU hMenu, LPMENUINFO lpMenuInfo)
{
    if (!lpMenuInfo || !IsMenu(hMenu))
        return FALSE;
    CMenu *pMenu = (CMenu *)GetWindowLongPtr(hMenu, GWL_OPAQUE);
    if (pMenu)
    {
        return pMenu->GetMenuInfo(lpMenuInfo);
    }
    return FALSE;
}

BOOL WINAPI SetMenuInfo(HMENU hMenu, LPCMENUINFO lpMenuInfo)
{
    if (!lpMenuInfo || !IsMenu(hMenu))
        return FALSE;
    CMenu *pMenu = (CMenu *)GetWindowLongPtr(hMenu, GWL_OPAQUE);
    if (pMenu)
    {
        return pMenu->SetMenuInfo(lpMenuInfo);
    }
    return FALSE;
}

BOOL WINAPI SetMenuContextHelpId(HMENU hMenu, DWORD dwHelpID)
{
    if (!IsMenu(hMenu))
        return FALSE;
    CMenu *pMenu = (CMenu *)GetWindowLongPtr(hMenu, GWL_OPAQUE);
    if (pMenu)
    {
        return pMenu->SetContextHelpId(dwHelpID);
    }
    return FALSE;
}

DWORD WINAPI GetMenuContextHelpId(HMENU hMenu)
{
    if (!IsMenu(hMenu))
        return FALSE;
    CMenu *pMenu = (CMenu *)GetWindowLongPtr(hMenu, GWL_OPAQUE);
    if (pMenu)
    {
        return pMenu->GetContextHelpId();
    }
    return FALSE;
}

BOOL WINAPI IsMenu(HMENU hMenu)
{
    if (!IsWindow(hMenu))
        return FALSE;
    char szCls[MAX_ATOM_LEN + 1] = { 0 };
    GetClassNameA(hMenu, szCls, MAX_ATOM_LEN + 1);
    return strcmp(szCls, WC_MENUA) == 0;
}

BOOL WINAPI CheckMenuRadioItem(HMENU hMenu, UINT first, UINT last, UINT check, UINT flags)
{
    if (!IsMenu(hMenu))
        return FALSE;
    CMenu *pMenu = (CMenu *)GetWindowLongPtr(hMenu, GWL_OPAQUE);
    if (pMenu)
    {
        return pMenu->CheckMenuRadioItem(first, last, check, flags);
    }
    return FALSE;
}

BOOL WINAPI InsertMenuA(HMENU hMenu, UINT uPosition, UINT uFlags, UINT_PTR uIDNewItem, LPCSTR lpNewItem)
{
    if (!IsMenu(hMenu))
        return FALSE;
    CMenu *pMenu = (CMenu *)GetWindowLongPtr(hMenu, GWL_OPAQUE);
    if (pMenu)
    {
        return pMenu->InsertMenu(uPosition, uFlags, uIDNewItem, lpNewItem);
    }
    return FALSE;
}

BOOL WINAPI InsertMenuW(HMENU hMenu, UINT uPosition, UINT uFlags, UINT_PTR uIDNewItem, LPCWSTR lpNewItem)
{
    if ((uFlags & (MF_BITMAP | MF_OWNERDRAW)) == 0 && lpNewItem)
    {
        std::string str;
        tostring(lpNewItem, -1, str);
        return InsertMenuA(hMenu, uPosition, uFlags, uIDNewItem, str.c_str());
    }
    else
    {
        return InsertMenuA(hMenu, uPosition, uFlags, uIDNewItem, (LPCSTR)lpNewItem);
    }
}

BOOL WINAPI SetMenuItemInfoA(HMENU hMenu, UINT item, UINT fByPosition, LPCMENUITEMINFOA lpmi)
{
    if (!IsMenu(hMenu))
        return FALSE;
    CMenu *pMenu = (CMenu *)GetWindowLongPtr(hMenu, GWL_OPAQUE);
    if (pMenu)
    {
        return pMenu->SetMenuItemInfo(item, fByPosition, lpmi);
    }
    return FALSE;
}

BOOL WINAPI GetMenuItemInfoA(HMENU hMenu, UINT item, UINT fByPosition, LPCMENUITEMINFOA lpmi)
{
    if (!IsMenu(hMenu))
        return FALSE;
    CMenu *pMenu = (CMenu *)GetWindowLongPtr(hMenu, GWL_OPAQUE);
    if (lpmi && pMenu)
    {
        return pMenu->GetMenuItemInfo(item, fByPosition, lpmi);
    }
    return FALSE;
}

BOOL WINAPI InsertMenuItemA(HMENU hMenu, UINT item, UINT fByPosition, LPCMENUITEMINFOA lpmi)
{
    if (!IsMenu(hMenu))
        return FALSE;
    CMenu *pMenu = (CMenu *)GetWindowLongPtr(hMenu, GWL_OPAQUE);
    if (lpmi && pMenu)
    {
        return pMenu->InsertMenuItem(item, fByPosition, lpmi);
    }
    return FALSE;
}

BOOL WINAPI SetMenuItemInfoW(HMENU hMenu, UINT item, UINT fByPosition, LPCMENUITEMINFOW lpmi)
{
    if (!lpmi)
        return FALSE;
    bool bString = (lpmi->fMask & MIIM_STRING) != 0 || ((lpmi->fMask & MIIM_TYPE) != 0 && !(lpmi->fType & (MF_BITMAP | MF_OWNERDRAW)));
    if (bString)
    {
        std::string str;
        if (lpmi->dwTypeData)
            tostring(lpmi->dwTypeData, lpmi->cch > 0 ? (int)lpmi->cch : -1, str);
        MENUITEMINFOA info = *(MENUITEMINFOA *)lpmi;
        info.cbSize = sizeof(info);
        info.dwTypeData = (LPSTR)str.c_str();
        info.cch = (UINT)str.size();
        return SetMenuItemInfoA(hMenu, item, fByPosition, &info);
    }
    else
    {
        return SetMenuItemInfoA(hMenu, item, fByPosition, (MENUITEMINFOA *)lpmi);
    }
}

BOOL WINAPI GetMenuItemInfoW(HMENU hMenu, UINT item, UINT fByPosition, LPCMENUITEMINFOW lpmi)
{
    if (!lpmi || lpmi->cbSize != sizeof(MENUITEMINFOW))
        return FALSE;
    MENUITEMINFOA info = {};
    info.cbSize = sizeof(MENUITEMINFOA);
    info.fMask = lpmi->fMask;
    info.fType = lpmi->fType;
    info.fState = lpmi->fState;
    info.wID = lpmi->wID;
    info.hSubMenu = lpmi->hSubMenu;
    info.hbmpChecked = lpmi->hbmpChecked;
    info.hbmpUnchecked = lpmi->hbmpUnchecked;
    info.dwItemData = lpmi->dwItemData;
    info.hbmpItem = lpmi->hbmpItem;

    LPWSTR wbuf = lpmi->dwTypeData;
    UINT wcch = lpmi->cch;
    bool bNeedString = (lpmi->fMask & MIIM_STRING) != 0 || ((lpmi->fMask & MIIM_TYPE) != 0 && !(lpmi->fType & (MF_BITMAP | MF_OWNERDRAW)));
    std::vector<char> buf;
    if (bNeedString)
    {
        MENUITEMINFOA probe = info;
        probe.fMask = MIIM_STRING;
        probe.dwTypeData = nullptr;
        probe.cch = 0;
        /* 先用空缓冲区查询 ASCII 长度（失败时 cch 返回所需大小，含结尾 0）。 */
        GetMenuItemInfoA(hMenu, item, fByPosition, &probe);
        UINT need = probe.cch > 0 ? probe.cch : 1;
        buf.resize(need);
        info.dwTypeData = buf.data();
        info.cch = need;
    }
    BOOL ret = GetMenuItemInfoA(hMenu, item, fByPosition, &info);

    const UINT mask = lpmi->fMask;
    if (mask & (MIIM_FTYPE | MIIM_TYPE))
        lpmi->fType = info.fType;
    if (mask & MIIM_STATE)
        lpmi->fState = info.fState;
    if (mask & MIIM_ID)
        lpmi->wID = info.wID;
    if (mask & MIIM_SUBMENU)
        lpmi->hSubMenu = info.hSubMenu;
    if (mask & MIIM_CHECKMARKS)
    {
        lpmi->hbmpChecked = info.hbmpChecked;
        lpmi->hbmpUnchecked = info.hbmpUnchecked;
    }
    if (mask & MIIM_DATA)
        lpmi->dwItemData = info.dwItemData;
    if (mask & MIIM_BITMAP)
        lpmi->hbmpItem = info.hbmpItem;

    if (bNeedString)
    {
        if (ret)
        {
            std::wstring wstr;
            towstring(info.dwTypeData, -1, wstr);
            if (wbuf && wcch >= wstr.size() + 1)
            {
                wcscpy(wbuf, wstr.c_str());
                lpmi->cch = (UINT)wstr.size();
            }
            else
            {
                lpmi->cch = (UINT)(wstr.size() + 1);
                ret = FALSE;
            }
        }
        else
        {
            lpmi->cch = info.cch;
        }
    }
    return ret;
}

BOOL WINAPI InsertMenuItemW(HMENU hMenu, UINT item, UINT fByPosition, LPCMENUITEMINFOW lpmi)
{
    if (!lpmi)
        return FALSE;
    bool bString = (lpmi->fMask & MIIM_STRING) != 0 || ((lpmi->fMask & MIIM_TYPE) != 0 && !(lpmi->fType & (MF_BITMAP | MF_OWNERDRAW)));
    if (bString)
    {
        std::string str;
        if (lpmi->dwTypeData)
            tostring(lpmi->dwTypeData, lpmi->cch > 0 ? (int)lpmi->cch : -1, str);
        MENUITEMINFOA info = *(MENUITEMINFOA *)lpmi;
        info.cbSize = sizeof(info);
        info.dwTypeData = (LPSTR)str.c_str();
        info.cch = (UINT)str.size();
        return InsertMenuItemA(hMenu, item, fByPosition, &info);
    }
    else
    {
        return InsertMenuItemA(hMenu, item, fByPosition, (MENUITEMINFOA *)lpmi);
    }
}

BOOL WINAPI AppendMenuA(HMENU hMenu, UINT uFlags, UINT_PTR uIDNewItem, LPCSTR lpNewItem)
{
    return InsertMenuA(hMenu, -1, uFlags, uIDNewItem, lpNewItem);
}

BOOL WINAPI AppendMenuW(HMENU hMenu, UINT uFlags, UINT_PTR uIDNewItem, LPCWSTR lpNewItem)
{
    if ((uFlags & (MF_BITMAP | MF_OWNERDRAW)) == 0 && lpNewItem)
    {
        std::string str;
        tostring(lpNewItem, -1, str);
        return AppendMenuA(hMenu, uFlags, uIDNewItem, str.c_str());
    }
    else
    {
        return AppendMenuA(hMenu, uFlags, uIDNewItem, (LPCSTR)lpNewItem);
    }
}

BOOL WINAPI GetMenuStringA(HMENU hMenu, UINT uIDItem, LPSTR lpString, int cchMax, UINT uFlag)
{
    MENUITEMINFOA mmi = {};
    mmi.cbSize = sizeof(MENUITEMINFOA);
    mmi.fMask = MIIM_STRING;
    mmi.cch = cchMax;
    mmi.dwTypeData = lpString;
    return GetMenuItemInfoA(hMenu, uIDItem, (uFlag & MF_BYCOMMAND) ? FALSE : TRUE, &mmi);
}

BOOL WINAPI GetMenuStringW(HMENU hMenu, UINT uIDItem, LPWSTR lpString, int cchMax, UINT uFlag)
{
    char buf[1024];
    if (!GetMenuStringA(hMenu, uIDItem, buf, sizeof(buf), uFlag))
    {
        return FALSE;
    }
    int len = MultiByteToWideChar(CP_ACP, 0, buf, -1, lpString, cchMax);
    return len > 0;
}

BOOL WINAPI EndMenu()
{
    CMenu::EndMenu();
    return TRUE;
}

BOOL WINAPI IsMenuTracking()
{
    return s_MenuData != nullptr && !s_MenuData->IsMenuExited();
}

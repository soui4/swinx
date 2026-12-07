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
/* 菜单循环会阻塞在 WaitMessage 上，用它定期唤醒并复查「菜单是否还持有焦点」。 */
#define TIMERID_MENU_POLL      101
#define TIMESPAN_MENU_POLL     15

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

    void SetHotItem(bool bHot);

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
    bool m_bIsHotItem = false;

    UINT m_uMenuFlag;

    UINT m_id;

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
    int m_iHoverItem = -1;

  protected:
    int GetNextMenuItem(int iItem, BOOL bForword);

    void DrawItemLoop(HDC memdc, RECT clentRc);

    SIZE CalcMenuSize();

    void InvalidateItem(int iItem);

    int Pos2Item(POINT pt) const;

    SMenuItem *GetMenuItem(int iItem);

    BOOL HoverItem(int iItem);

    BOOL SelectItem(int iItem);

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

    BOOL InsertMenuItem(UINT item, BOOL fByPosition, LPCMENUITEMINFOA lpmi);

    BOOL SetMenuItemInfo(UINT item, BOOL fByPosition, LPCMENUITEMINFOA lpmi);

    BOOL GetMenuItemInfo(UINT item, BOOL fByPosition, LPCMENUITEMINFOA lpmi);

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

    void OnLButtonUp(UINT nFlags, POINT point);

    void OnMouseMove(UINT nFlags, POINT point);

    void OnMouseLeave();

    BEGIN_MSG_MAP_EX(CMenu)
        MSG_WM_MOUSEMOVE(OnMouseMove)
        MSG_WM_PAINT(OnPaint)
        MSG_WM_MOUSELEAVE(OnMouseLeave)
        MSG_WM_LBUTTONUP(OnLButtonUp)
        MSG_WM_KEYDOWN(OnKeyDown)
        MSG_WM_TIMER(OnTimer)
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
        : m_bExit(FALSE)
        , m_nCmdID(-1)
        , m_hOwner(hOwner)
    {
    }

    BOOL IsMenuWnd(HWND hWnd)
    {
        for (auto ite : m_lstMenu)
        {
            if (ite->m_hWnd == hWnd)
                return TRUE;
        }
        return FALSE;
    }

    void PushMenu(CMenu *pMenu)
    {
        m_lstMenu.push_back(pMenu);
    }

    CMenu *GetMenu()
    {
        if (m_lstMenu.empty())
            return 0;
        return m_lstMenu.back();
    }

    CMenu *PopMenu()
    {
        if (m_lstMenu.empty())
            return 0;
        CMenu *pMenuEx = m_lstMenu.back();
        m_lstMenu.pop_back();
        return pMenuEx;
    }

    CMenu *SMenuFromHwnd(HWND hWnd)
    {
        for (auto ite : m_lstMenu)
        {
            if (ite->m_hWnd == hWnd)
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
        for (auto ite : m_lstMenu)
        {
            ::ShowWindow(ite->m_hWnd, SW_HIDE);
        }
        m_lstMenu.clear();
        m_bExit = TRUE;
        m_nCmdID = nCmdID;
    }

    int GetCmdID()
    {
        return m_nCmdID;
    }

    HWND GetOwner()
    {
        return m_hOwner;
    }

  protected:
    std::list<CMenu *> m_lstMenu;
    LPTPMPARAMS m_prcRect = nullptr;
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
        SIZE szSize;
        ::GetTextExtentPoint32A(hdc, m_strTitle.c_str(), m_strTitle.size(), &szSize);
        m_size.cx = szSize.cx + GetMenuCheckAreaWidth() + MENU_TRAILING_PAD;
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
    return (m_uMenuFlag & 0b11) == MF_ENABLED;
}

void SMenuItem::SetSelect(bool bSel)
{
    m_uMenuFlag = bSel ? (m_uMenuFlag | MF_HILITE) : (m_uMenuFlag & (~MF_HILITE));
}

void SMenuItem::SetCheck(bool bCheck)
{
    m_uMenuFlag = bCheck ? (m_uMenuFlag | MF_CHECKED) : (m_uMenuFlag & (~MF_CHECKED));
}

void SMenuItem::SetHotItem(bool bHot)
{
    m_uMenuFlag = bHot ? (m_uMenuFlag | MF_HILITE) : (m_uMenuFlag & (~MF_HILITE));
}

UINT SMenuItem::GetDrawState() const
{
    UINT state = 0;

    if (m_uMenuFlag & MF_HILITE)
        state |= ODS_HOTLIGHT | ODS_SELECTED;
    if (m_uMenuFlag & MF_CHECKED)
        state |= ODS_CHECKED;
    if (m_uMenuFlag & MF_GRAYED)
        state |= ODS_GRAYED;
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
    : m_bMenuInitialized(FALSE)
    /* SOUI 的 SMenu 用 GetMenuInfo(MIM_MENUDATA) 判断一个弹出菜单上是否已经
     * 挂了 SMenuAttr：这里不初始化时是堆上的随机值，它会被当成有效指针跳过
     * 挂接，菜单销毁阶段再对随机值 Release 直接崩溃（换肤菜单的二级弹窗
     * 就是由 CreatePopupMenu 现场创建的）。 */
    , m_dwMenuData(0)
{
}

CMenu::~CMenu(void)
{
    DestroyMenu();
}

int CMenu::GetNextMenuItem(int iItem, BOOL bForword)
{
    int change = bForword ? 1 : -1;
    int next = iItem + change;
    for (;;)
    {
        if (next < 0 || next >= (int)m_lsMenuItem.size())
        {
            next = -1;
            break;
        }
        if ((m_lsMenuItem[next].m_uMenuFlag & MF_DISABLED) == 0)
            break;
        next += change;
    }
    return next;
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

void CMenu::DrawItemLoop(HDC memdc, RECT clentRc)
{
    const SIZE checkSize = GetMenuCheckMarkSize();
    const int checkArea = checkSize.cx + MENU_CHECK_TO_TEXT_GAP;
    HPEN Pen = CreatePen(PS_SOLID, 2, RGB_MENU_CHECKBOX);
    HBRUSH Brush = CreateSolidBrush(RGB_MENU_POPUP);
    SetBkMode(memdc, TRANSPARENT);
    SelectObject(memdc, Pen);
    SelectObject(memdc, Brush);

    HBRUSH GrayBrush = CreateSolidBrush(GetSysColor(RGB_MENU_GRAY_TEXT));

    int drawY = clentRc.top;

    for (const auto &ite : m_lsMenuItem)
    {
        const SIZE &size = ite.m_size;
        RECT rc{ clentRc.left, drawY, clentRc.right, drawY + size.cy };

        if (!ite.IsOwnerDraw())
        {
            const char *txt = ite.m_strTitle.c_str();
            if (ite.IsSeparator())
            {
                HBRUSH hbr = CreateSolidBrush(RGB_MENU_SEPARATOR);
                FillRect(memdc, &rc, hbr);
                DeleteObject(hbr);
                drawY += size.cy;
                continue;
            }
            if (txt == nullptr)
            {
                drawY += size.cy;
                continue;
            }

            UINT state = ite.GetDrawState();

            if (ite.IsEnable() && state & (ODS_HOTLIGHT /* | ODS_SELECTED*/))
            {
                RECT rcBk{ clentRc.left, drawY, clentRc.right, drawY + size.cy };
                HBRUSH hbr = CreateSolidBrush(state & ODS_SELECTED ? RGB_MENU_SEL_BK : RGB_MENU_HOTLIGHT_BK);
                FillRect(memdc, &rcBk, hbr);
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
                if (BackUpBrush)
                {
                    SelectObject(memdc, BackUpBrush);
                }
                if (BackUpPen)
                {
                    SelectObject(memdc, BackUpPen);
                }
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
                DrawTextA(memdc, strTitle.c_str(), -1, &rcText,
                          DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_END_ELLIPSIS);
                DrawTextA(memdc, pTab + 1, -1, &rcKey,
                          DT_SINGLELINE | DT_VCENTER | DT_RIGHT | DT_END_ELLIPSIS);
            }
            else
            {
                DrawTextA(memdc, txt, -1, &rcText, DT_SINGLELINE | DT_VCENTER);
            }

            if (oldBrush)
            {
                SelectObject(memdc, oldBrush);
            }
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
            // 同一基准 MENU_CHECK_BASE_SIZE）。此前用写死的 4x6 逻辑像素，
            // 高分屏下菜单文字/行高已放大，箭头却保持原尺寸，显得很小且偏上。
            const int arrowW = MulDiv(4, checkSize.cx, MENU_CHECK_BASE_SIZE);
            const int arrowH = MulDiv(6, checkSize.cy, MENU_CHECK_BASE_SIZE);
            const int arrowRight = MulDiv(10, checkSize.cx, MENU_CHECK_BASE_SIZE);
            const int itemH = rc.bottom - rc.top;
            POINT pt[3] = {};
            pt[0].x = rc.right - arrowRight;
            pt[0].y = rc.top + (itemH - arrowH) / 2;
            pt[1].x = pt[0].x + arrowW;
            pt[1].y = rc.top + itemH / 2;
            pt[2].x = pt[0].x;
            pt[2].y = pt[0].y + arrowH;
            Polygon(memdc, pt, 3);
        }

        drawY += size.cy;
    }
    DeleteObject(Pen);
    DeleteObject(Brush);
    DeleteObject(GrayBrush);
}

BOOL CMenu::InsertMenu(UINT uPos, UINT uFlag, UINT_PTR uIDNewItem, LPCSTR lpNewItem)
{
    auto ite = m_lsMenuItem.begin();
    if (uFlag & MF_BYPOSITION)
    {
        if (uPos >= m_lsMenuItem.size())
            ite = m_lsMenuItem.end();
    }
    else
    {
        for (; ite < m_lsMenuItem.end(); ite++)
        {
            if (ite->m_id == uPos)
            {
                break;
            }
        }
    }

    auto iteItem = m_lsMenuItem.insert(ite, SMenuItem(this));
    iteItem->m_id = uIDNewItem;

    if ((MF_BITMAP | MF_OWNERDRAW) & uFlag)
    {
        iteItem->m_data = lpNewItem;
    }
    else if (lpNewItem)
    {
        iteItem->m_strTitle = lpNewItem;
    }
    iteItem->SetMenuFlag(uFlag);
    if (uFlag & MF_POPUP)
    {
        if (!IsWindow((HWND)uIDNewItem))
            return FALSE;
        CMenu *pMenu = (CMenu *)GetWindowLongPtr((HWND)uIDNewItem, GWL_OPAQUE);
        if (pMenu)
        {
            iteItem->m_pSubMenu.reset(pMenu);
            iteItem->m_pSubMenu->SetParent(this);
        }
    }

    return TRUE;
}

BOOL CMenu::SetMenuItemInfo(UINT item, BOOL fByPosition, LPCMENUITEMINFOA lpmi)
{
    SMenuItem *pItem = nullptr;
    if (!fByPosition)
    {
        pItem = FindItem(item);
    }
    else if (item < m_lsMenuItem.size())
        pItem = &m_lsMenuItem[item];
    if (pItem)
    {
        // MIIM_BITMAP        0x00000080 检索或设置 hbmpItem 成员。
        //  MIIM_CHECKMARKS 0x00000008 检索或设置 hbmpChecked 和 hbmpUnchecked 成员。
        //  MIIM_DATA 0x00000020 检索或设置 dwItemData 成员。
        //  MIIM_FTYPE 0x00000100 检索或设置 fType 成员。
        //  MIIM_ID 0x00000002 检索或设置 wID 成员。
        //  MIIM_STATE 0x00000001 检索或设置 fState 成员。
        //  MIIM_STRING 0x00000040 检索或设置 dwTypeData 成员。
        //  MIIM_SUBMENU 0x00000004 检索或设置 hSubMenu 成员。
        //  MIIM_TYPE 0x00000010 检索或设置 fType 和 dwTypeData 成员。
        if (lpmi->fMask & MIIM_SUBMENU)
        {
            pItem->SetPopup(true);
            pItem->m_pSubMenu.reset((CMenu *)GetWindowLongPtr(lpmi->hSubMenu, GWL_OPAQUE));
            pItem->m_pSubMenu.get()->SetParent(this);
        }
        if (lpmi->fMask & MIIM_DATA)
        {
            pItem->m_data = (LPCSTR)lpmi->dwItemData;
        }
        // 原实现漏了 MIIM_FTYPE / MIIM_STATE：SOUI 的菜单项是 owner-draw 的，
        // 一旦走 SetMenuItemInfo 设置 fType=MF_OWNERDRAW 而这里丢掉，
        // IsOwnerDraw() 就为 false，菜单会退回默认绘制——'\t' 分隔的快捷键
        // 于是被当成普通字符画成 .notdef 方块，且左右两列不再对齐。
        if (lpmi->fMask & (MIIM_FTYPE | MIIM_TYPE))
        {
            pItem->ModifyMenuFlag(lpmi->fType);
        }
        if (lpmi->fMask & MIIM_STATE)
        {
            pItem->ModifyMenuFlag(lpmi->fState);
        }
        if (lpmi->fMask & MIIM_ID)
        {
            pItem->m_id = lpmi->wID;
        }
        return TRUE;
    }
    return FALSE;
}

BOOL CMenu::GetMenuItemInfo(UINT item, BOOL fByPosition, LPCMENUITEMINFOA lpmi)
{
    if (_IsGoodcbSizePtr(lpmi))
    {
        SMenuItem *pItem = nullptr;
        if (!fByPosition)
        {
            pItem = FindItem(item);
        }
        else if (item < m_lsMenuItem.size())
            pItem = &m_lsMenuItem[item];

        if (pItem)
        {
            if (lpmi->fMask & (MIIM_FTYPE | MIIM_TYPE))
            {
                lpmi->fType = pItem->IsSeparator() ? MF_SEPARATOR : MF_STRING;
            }
            if (lpmi->fMask & MIIM_STATE)
            {
                lpmi->fState = pItem->m_uMenuFlag;
            }
            if (lpmi->fMask & MIIM_ID)
            {
                lpmi->wID = pItem->m_id;
            }
            if (lpmi->fMask & MIIM_STRING)
            {
                if (lpmi->cch < pItem->m_strTitle.size())
                {
                    lpmi->cch = pItem->m_strTitle.size();
                    return FALSE;
                }
                lpmi->cch = pItem->m_strTitle.size();
                strcpy(lpmi->dwTypeData, pItem->m_strTitle.c_str());
            }
            if (lpmi->fMask & MIIM_SUBMENU)
            {
                CMenu *subMenu = pItem->GetSubMenu();
                if (subMenu)
                    lpmi->hSubMenu = subMenu->GetHMenu();
                else
                    lpmi->hSubMenu = 0;
            }
            if (lpmi->fMask & MIIM_DATA)
            {
                lpmi->dwItemData = (ULONG_PTR)pItem->m_data;
            }
            return TRUE;
        }
    }
    return FALSE;
}

BOOL CMenu::EnableMenuItem(UINT uIDEnableItem, UINT uEnable)
{
    SMenuItem *item = FindItem(uIDEnableItem, uEnable);
    if (item)
    {
        UINT lastState = item->m_uMenuFlag;
        item->ModifyMenuFlag(uEnable & 0b11);
        return lastState;
    }
    return -1;
}

BOOL CMenu::GetMenuInfo(LPMENUINFO lpMenuInfo)
{
    if (_IsGoodcbSizePtr(lpMenuInfo))
    {
        if (lpMenuInfo->fMask & MIM_MENUDATA)
        {
            lpMenuInfo->dwMenuData = m_dwMenuData;
        }
    }
    return FALSE;
}

BOOL CMenu::SetMenuInfo(LPCMENUINFO lpMenuInfo)
{
    if (_IsGoodcbSizePtr(lpMenuInfo))
    {
        if (lpMenuInfo->fMask & MIM_MENUDATA)
        {
            m_dwMenuData = lpMenuInfo->dwMenuData;
        }
    }
    return FALSE;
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
    if (iItem < 0 || iItem >= (int)m_lsMenuItem.size())
        return FALSE;
    GetClientRect(m_hWnd, prc);

    for (int i = 0; i < iItem; i++)
    {
        prc->top += m_lsMenuItem[i].m_size.cy;
    }
    prc->bottom = prc->top + m_lsMenuItem[iItem].m_size.cy;
    return TRUE;
}

int CMenu::Pos2Item(POINT pt) const
{
    int cy = 0;
    for (int i = 0; i < (int)m_lsMenuItem.size(); i++)
    {
        cy += m_lsMenuItem[i].m_size.cy;
        if (pt.y < cy)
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
    if (!s_MenuData)
        s_MenuData = new SMenuRunData(hOwner);

    s_MenuData->m_prcRect = prcRect;

    HWND hForeground = ::GetForegroundWindow();
    ShowMenu(flag, x, y);
#if defined(__APPLE__)
    /* macOS：AppKit 不向非激活应用投递 mouseMoved（状态栏/菜单是不抢焦点
     * 的 NSNonactivatingPanel），只靠消息循环菜单项不会 hover；用户点到
     * 其它应用时本进程也收不到消息。跟踪期间由平台层补发鼠标移动并在
     * 点击外部时投递 WM_CANCELMODE。 */
    swinxBeginMenuTracking(m_hWnd);
#endif
    /* 菜单持有焦点，交互由窗口消息正常驱动；定时器只负责在 WaitMessage
     * 阻塞期间周期性复查「菜单是否还是激活窗口」。不调用 SetCapture：
     * 捕获会把鼠标移动全送到根菜单窗口，二级菜单就收不到 WM_MOUSEMOVE，
     * 菜单项也就没有高亮。 */
    ::SetTimer(m_hWnd, TIMERID_MENU_POLL, TIMESPAN_MENU_POLL, NULL);
    RunMenu(hForeground);
    ::KillTimer(m_hWnd, TIMERID_MENU_POLL);
#if defined(__APPLE__)
    swinxEndMenuTracking(m_hWnd);
#endif
    HideMenu(FALSE);
    OnMenuEnd();

    int nRet = s_MenuData->GetCmdID();

    delete s_MenuData;
    s_MenuData = nullptr;

    if (flag & TPM_RETURNCMD)
    {
        return nRet;
    }
    else
    {
        ::SendMessage(hOwner, WM_COMMAND, MAKEWPARAM(nRet, 0), 0);
        return TRUE;
    }
}

/* 菜单窗保持创建时的样式（WS_EX_TOOLWINDOW）：override-redirect 才和输入法
 * 状态栏、候选窗同层，不会被它们压住。键盘焦点由平台层在窗口显示时交给根
 * 菜单（它按 IsMenu() 识别菜单窗），菜单因此能靠「失去焦点」感知用户点到了
 * 别的窗口——那类点击在 XWayland 的指针抓取下完全看不到（原生 Wayland 窗口
 * 的按键不会变成 X 事件）。子菜单在根菜单之后显示，平台层不会为它重复借焦点。
 */
void CMenu::ShowMenu(UINT uFlag, int x, int y)
{
    SendInitPopupMenu2Owner(0);

    SIZE szMenu = CalcMenuSize();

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
        y -= szMenu.cy / 2;
    }
    else if (uFlag & TPM_BOTTOMALIGN)
    {
        y -= szMenu.cy;
    }

    HMONITOR hMor = MonitorFromWindow(m_hWnd, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi = {};
    mi.cbSize = sizeof(MONITORINFO);
    GetMonitorInfo(hMor, &mi);

    RECT rcMenu{ x, y, x + szMenu.cx, y + szMenu.cy };
    RECT rcInter;
    RECT rcMointor = mi.rcMonitor;

    if (s_MenuData->m_prcRect && (s_MenuData->m_prcRect->cbSize == sizeof(TPMPARAMS)))
    {
        SubtractRect(&rcMointor, &(mi.rcMonitor), &(s_MenuData->m_prcRect->rcExclude));
    }

    IntersectRect(&rcInter, &rcMenu, &rcMointor);

    int subMenuOffset = 2;

    if (EqualRect(&rcInter, &rcMenu))
    {
        if (m_pParent)
        {
            RECT rcParent;
            GetWindowRect(m_pParent->m_hWnd, &rcParent);
            if (rcMenu.right > rcMointor.right)
            {
                x = x - szMenu.cx - (rcParent.right - rcParent.left) - subMenuOffset;
                rcMenu.right = rcMenu.right - rcMenu.left + x;
                rcMenu.left = x;
            }
            else
            {
                x = x + subMenuOffset;
                rcMenu.right = rcMenu.right - rcMenu.left + x;
                rcMenu.left = x;
            }

            int xOffset = 0, yOffset = 0;
            if (rcMenu.left < rcMointor.left)
                xOffset = rcMointor.left - rcMenu.left;
            else if (rcMenu.right > rcMointor.right)
                xOffset = rcMointor.right - rcMenu.right;
            if (rcMenu.top < rcMointor.top)
                yOffset = rcMointor.top - rcMenu.top;
            else if (rcMenu.bottom > rcMointor.bottom)
                yOffset = rcMointor.bottom - rcMenu.bottom;

            ::OffsetRect(&rcMenu, xOffset, yOffset);
        }
        else
        {
            if (rcMenu.right > rcMointor.right)
            {
                x = x - szMenu.cx;
                rcMenu.right = rcMenu.right - rcMenu.left + x;
                rcMenu.left = x;
            }
            else
            {
                rcMenu.right = rcMenu.right - rcMenu.left + x;
                rcMenu.left = x;
            }

            if (rcMenu.top < rcMointor.top)
            {
                y = y + szMenu.cy;
                rcMenu.bottom = rcMenu.bottom - rcMenu.top + y;
                rcMenu.top = y;
            }
            if (rcMenu.bottom > rcMointor.bottom)
            {
                y = y - szMenu.cy;
                rcMenu.bottom = rcMenu.bottom - rcMenu.top + y;
                rcMenu.top = y;
            }
        }
    }
    else
    {
        // Partially outside the monitor: a sub menu that does not fit on the
        // right flips to the left of its owner instead of being cut off (the
        // status bar menu is opened at the bottom-right corner, where this is
        // the common case), then the whole popup is clamped to the monitor.
        if (m_pParent)
        {
            if (rcMenu.right > rcMointor.right)
            {
                RECT rcParent;
                GetWindowRect(m_pParent->m_hWnd, &rcParent);
                x = x - szMenu.cx - (rcParent.right - rcParent.left) - subMenuOffset;
            }
            else
            {
                x = x + subMenuOffset;
            }
        }
        rcMenu.right = rcMenu.right - rcMenu.left + x;
        rcMenu.left = x;

        int xOffset = 0, yOffset = 0;
        if (rcMenu.left < rcMointor.left)
            xOffset = rcMointor.left - rcMenu.left;
        else if (rcMenu.right > rcMointor.right)
            xOffset = rcMointor.right - rcMenu.right;
        if (rcMenu.top < rcMointor.top)
            yOffset = rcMointor.top - rcMenu.top;
        else if (rcMenu.bottom > rcMointor.bottom)
            yOffset = rcMointor.bottom - rcMenu.bottom;
        ::OffsetRect(&rcMenu, xOffset, yOffset);
    }

    SetWindowPos(m_hWnd, HWND_TOPMOST, rcMenu.left, rcMenu.top, szMenu.cx, szMenu.cy, SWP_SHOWWINDOW | SWP_NOACTIVATE);
    s_MenuData->PushMenu(this);
}

void CMenu::HideMenu(BOOL bUncheckParentItem)
{
    if (IsWindowVisible(m_hWnd))
    {
        HideSubMenu();
        ShowWindow(m_hWnd, SW_HIDE);
        s_MenuData->PopMenu();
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
    if (m_iHoverItem != -1)
    {
        SMenuItem *pItem = GetMenuItem(m_iHoverItem);
        if (pItem)
            pItem->SetHotItem(false);
        m_iHoverItem = -1;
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
    HWND hCurMenu(0);
    /* 根菜单是能拿键盘焦点的 override-redirect 窗口：弹出时由平台层直接
     * XSetInputFocus 把焦点交给它，关闭时归还（平台层用 IsMenu() 识别菜单
     * 窗，只给本次会话里第一个显示的菜单窗借焦点）。焦点在菜单手上时，用户
     * 点到别的窗口——包括原生 Wayland 窗口——焦点都会被转走，菜单随即失去
     * 前台状态。这是「点到菜单外」的原生信号，等价于 Windows 下菜单所在的
     * 模态循环，不需要抓取指针，也不需要猜光标位置。子菜单不重复借焦点：
     * 在主菜单与子菜单之间移动不会打断根菜单的焦点，因此不会误关菜单。 */
    HWND hMenuRoot = hRoot;
    if (!s_MenuData->m_lstMenu.empty())
        hMenuRoot = s_MenuData->m_lstMenu.front()->m_hWnd;
    /* 取焦点是异步的（要等服务器发 FocusIn），在菜单真的成为前台窗口之前
     * 不能拿前台窗口做判据，否则菜单刚弹出就因为「前台还不是菜单」关掉自己。 */
    BOOL bMenuActive = FALSE;

    if (s_MenuData->GetOwner())
        ::SendMessageA(s_MenuData->GetOwner(), WM_ENTERMENULOOP, 0, 0);
    for (;;)
    {

        if (s_MenuData->IsMenuExited())
        {
            break;
        }

#if !defined(__APPLE__)
        /* cocoa 的 GetForegroundWindow 只返回本进程最上层窗口，菜单一显示
         * 它就变成菜单窗口，用它判断会立刻退出菜单；非激活状态下的外部
         * 点击改由平台事件监视处理。 */
        HWND hForeground = ::GetForegroundWindow();
        if (hForeground == hMenuRoot)
        {
            bMenuActive = TRUE;
        }
        else if (bMenuActive)
        {
            /* 焦点已经转到别的窗口：用户点到了菜单外面。 */
            s_MenuData->ExitMenu(0);
            break;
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

        /* 菜单持有焦点时，键盘消息会直接投递到菜单窗口；这里只做整体
         * 拦截。ALT 单独按下按 Windows 的约定直接退出菜单。 */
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
            // 同步为 windows自身菜单形为
            else
            {
                CMenu *pMenu = s_MenuData->SMenuFromHwnd(msg.hwnd);

                SMenuItem *pItem = pMenu->GetMenuItem(pMenu->m_iSelItem);
                if (pItem)
                {
                    if (CMenu *pHideMenu = pItem->GetSubMenu())
                    {
                        SMenuItem *pItem = pHideMenu->GetMenuItem(pHideMenu->m_iSelItem);
                        if (pItem)
                        {
                            pHideMenu = pItem->GetSubMenu();
                            if (pHideMenu)
                                pHideMenu->HideMenu(TRUE);
                        }
                    }
                }
            }
        }
        else if (msg.message == WM_QUIT)
        {
            bMsgQuit = TRUE;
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
    if (s_MenuData->GetOwner())
        ::SendMessageA(s_MenuData->GetOwner(), WM_EXITMENULOOP, 0, 0);
}

void CMenu::OnTimer(UINT_PTR timeID)
{
    if (timeID != TIMERID_POPSUBMENU)
    {
        SetMsgHandled(FALSE);
        return;
    }
    KillTimer(m_hWnd, timeID);
    if (m_iSelItem != -1)
    {
        PopupSubMenu(m_iSelItem, TRUE);
    }
}

void CMenu::OnSubMenuHided(BOOL bUncheckItem)
{
    if (bUncheckItem)
    {
        InvalidateItem(m_iSelItem);
        m_iSelItem = -1;
    }
}

void CMenu::PopupSubMenu(int iItem, BOOL bCheckFirstItem __attribute__((unused)))
{
    SMenuItem *pItem = GetMenuItem(iItem);
    if (!pItem)
        return;
    CMenu *pSubMenu = pItem->GetSubMenu();
    if (!pSubMenu)
        return;
    if (IsWindowVisible(pSubMenu->m_hWnd))
        return;
    pSubMenu->SendInitPopupMenu2Owner(0);

    RECT rcWnd;
    GetWindowRect(m_hWnd, &rcWnd);
    RECT rcItem;
    GetItemRect(iItem, &rcItem);
    POINT showpt;
    showpt.x = rcWnd.right + 5, showpt.y = rcWnd.top + rcItem.top;
    m_iSelItem = iItem;
    pSubMenu->ShowMenu(0, showpt.x, showpt.y);
}

BOOL CMenu::HoverItem(int iItem)
{
    if (iItem == m_iHoverItem)
        return TRUE;
    if (SMenuItem *pItem = GetMenuItem(m_iHoverItem))
    {
        pItem->SetHotItem(false);
        InvalidateItem(iItem);
    }
    m_iHoverItem = iItem;
    if (SMenuItem *pItem = GetMenuItem(iItem))
    {
        pItem->SetHotItem(true);
    }
    return TRUE;
}

BOOL CMenu::SelectItem(int iItem)
{
    if (iItem == m_iSelItem)
        return TRUE;
    if (SMenuItem *pItem = GetMenuItem(m_iSelItem))
    {
        pItem->SetSelect(FALSE);
        InvalidateItem(m_iSelItem);
        if (pItem->GetSubMenu())
        {
            pItem->GetSubMenu()->HideMenu(FALSE);
        }
    }
    m_iSelItem = iItem;
    if (SMenuItem *pItem = GetMenuItem(iItem))
    {
        pItem->SetSelect(TRUE);
        InvalidateItem(iItem);
        if (pItem->GetSubMenu())
        {
            KillTimer(m_hWnd, TIMERID_POPSUBMENU);
            SetTimer(m_hWnd, TIMERID_POPSUBMENU, TIMESPAN_PUPUPSUBMENU, nullptr);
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
    case VK_RETURN:
        if (m_iSelItem != -1)
        {
            CMenu *pSubMenu = m_lsMenuItem[m_iSelItem].GetSubMenu();
            if (pSubMenu)
            {
                PopupSubMenu(m_iSelItem, TRUE);
            }
            else
            {
                CMenu::EndMenu(m_lsMenuItem[m_iSelItem].m_id);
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
        KillTimer(m_hWnd, TIMERID_POPSUBMENU);
        PopupSubMenu(m_iSelItem, TRUE);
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

    HDC memdc = CreateCompatibleDC(hdc);
    HBITMAP bmp = CreateCompatibleBitmap(hdc, rcWnd.right - rcWnd.left, rcWnd.bottom - rcWnd.top);
    HGDIOBJ oldBmp = SelectObject(memdc, bmp);

    // 绘制默认背景
    int save = SaveDC(memdc);
    HBRUSH hbr = CreateSolidBrush(RGB_MENU_BK);
    FillRect(memdc, &rcWnd, hbr);
    // 绘制项
    DrawItemLoop(memdc, rcWnd);
    RestoreDC(memdc, save);
    BitBlt(hdc, rcWnd.left, rcWnd.top, rcWnd.right - rcWnd.left, rcWnd.bottom - rcWnd.top, memdc, 0, 0, SRCCOPY);

    SelectObject(memdc, oldBmp);
    DeleteObject(bmp);
    DeleteDC(memdc);

    EndPaint(m_hWnd, &ps);
}

void CMenu::OnLButtonUp(UINT nFlags __attribute__((unused)), POINT point)
{
    int iItem = Pos2Item(point);

    if (iItem != -1)
    {
        CMenu *pChildMenu = m_lsMenuItem[iItem].GetSubMenu();

        if (m_lsMenuItem[iItem].IsEnable() && pChildMenu == nullptr)
            CMenu::EndMenu(m_lsMenuItem[iItem].m_id);
        else if (pChildMenu)
        {
            KillTimer(m_hWnd, TIMERID_POPSUBMENU);
            m_iSelItem = iItem;
            PopupSubMenu(m_iSelItem, TRUE);
        }
    }
}

void CMenu::OnMouseMove(UINT nFlags __attribute__((unused)), POINT point)
{
    int newitem = Pos2Item(point);
    SMenuItem *pItem = GetMenuItem(newitem);
    if (pItem && pItem->IsEnable())
    {
        HoverItem(newitem);
        SelectItem(newitem);
    }
}

void CMenu::OnMouseLeave()
{
    HoverItem(-1);
}

BOOL CMenu::EndMenu(int nCmdId /*=0*/)
{
    if (!s_MenuData)
        return FALSE;
    s_MenuData->ExitMenu(nCmdId);
    ::PostMessage(s_MenuData->GetOwner(), WM_NULL, 0, 0);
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
    if (m_bMenuInitialized)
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

BOOL CMenu::InsertMenuItem(UINT item, BOOL fByPosition, LPCMENUITEMINFOA lpmi)
{
    UINT uFlag = lpmi->fType;
    if (fByPosition)
        uFlag |= MF_BYPOSITION;
    else
        uFlag |= MF_BYCOMMAND;
    return InsertMenu(item, uFlag, lpmi->wID, lpmi->dwTypeData);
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
    if (lpMenuInfo && !IsMenu(hMenu))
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
    if (lpMenuInfo && !IsMenu(hMenu))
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

BOOL WINAPI SetMenuItemInfoA(HMENU hMenu, UINT item, BOOL fByPosition, LPCMENUITEMINFOA lpmi)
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

BOOL WINAPI GetMenuItemInfoA(HMENU hMenu, UINT item, BOOL fByPosition, LPCMENUITEMINFOA lpmi)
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

BOOL WINAPI InsertMenuItemA(HMENU hMenu, UINT item, BOOL fByPosition, LPCMENUITEMINFOA lpmi)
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

BOOL WINAPI SetMenuItemInfoW(HMENU hMenu, UINT item, BOOL fByPosition, LPCMENUITEMINFOW lpmi)
{
    if (lpmi->fMask & MIIM_STRING)
    {
        std::string str;
        tostring(lpmi->dwTypeData, lpmi->cch, str);
        MENUITEMINFOA info = *(MENUITEMINFOA *)lpmi;
        info.dwTypeData = (LPSTR)str.c_str();
        return SetMenuItemInfoA(hMenu, item, fByPosition, &info);
    }
    else
    {
        return SetMenuItemInfoA(hMenu, item, fByPosition, (LPMENUITEMINFOA)lpmi);
    }
}

BOOL WINAPI GetMenuItemInfoW(HMENU hMenu, UINT item, BOOL fByPosition, LPCMENUITEMINFOW lpmi)
{
    MENUITEMINFOA info = *(MENUITEMINFOA *)lpmi;
    char *buf = nullptr;
    if (info.fMask & MIIM_STRING)
    {
        buf = new char[lpmi->cch * 4];
        info.cch = lpmi->cch * 4;
        info.dwTypeData = buf;
    }
    BOOL ret = GetMenuItemInfoA(hMenu, item, fByPosition, &info);
    *lpmi = *(MENUITEMINFOW *)&info;
    if (info.fMask & MIIM_STRING)
    {
        if (ret)
        {
            std::wstring wstr;
            towstring(buf, -1, wstr);
            if (lpmi->cch >= wstr.size())
            {
                lpmi->cch = wstr.size();
                wcscpy(lpmi->dwTypeData, wstr.c_str());
            }
        }
        delete[] buf;
    }
    return ret;
}

BOOL WINAPI InsertMenuItemW(HMENU hMenu, UINT item, BOOL fByPosition, LPCMENUITEMINFOW lpmi)
{
    if (lpmi->fMask & MIIM_STRING)
    {
        std::string str;
        tostring(lpmi->dwTypeData, lpmi->cch, str);
        MENUITEMINFOA info = *(MENUITEMINFOA *)lpmi;
        info.dwTypeData = (LPSTR)str.c_str();
        return InsertMenuItemA(hMenu, item, fByPosition, &info);
    }
    else
    {
        return InsertMenuItemA(hMenu, item, fByPosition, (LPMENUITEMINFOA)lpmi);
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

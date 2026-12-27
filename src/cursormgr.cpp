#include "cursormgr.h"
#ifndef __EMSCRIPTEN__
#include "cursors.hpp"
#endif
#include <assert.h>
#include "cursorid.h"
/* NOTE: function-local static, NOT a namespace-scope global.  On bare metal
 * (FreeRTOS) startup.c never runs __libc_init_array, so namespace-scope
 * objects with constructors are never initialized; a locked member mutex
 * then dead-locks.  A local static is constructed on first use instead. */
static CursorMgr &s_cursorMgr()
{
    static CursorMgr inst; // leak-on-purpose: never destructed
    return inst;
}

#ifndef __EMSCRIPTEN__
struct CData
{
    const unsigned char *buf;
    UINT length;
};

static bool getStdCursorCData(WORD wId, CData &data)
{
    bool ret = true;
    switch (wId)
    {
    case CIDC_MOVE:
        data.buf = drag_move_cur;
        data.length = sizeof(drag_move_cur);
        break;
    case CIDC_COPY:
        data.buf = drag_copy_cur;
        data.length = sizeof(drag_copy_cur);
        break;
    case CIDC_LINK:
        data.buf = drag_link_cur;
        data.length = sizeof(drag_link_cur);
        break;
    case CIDC_NODROP:
        data.buf = drag_nodrop_cur;
        data.length = sizeof(drag_nodrop_cur);
        break;
    case CIDC_ARROW:
        data.buf = ocr_normal_cur;
        data.length = sizeof(ocr_normal_cur);
        break;
        ;
    case CIDC_IBEAM:
        data.buf = ocr_ibeam_cur;
        data.length = sizeof(ocr_ibeam_cur);
        break;
        ;
    case CIDC_WAIT:
        data.buf = ocr_wait_cur;
        data.length = sizeof(ocr_wait_cur);
        break;
    case CIDC_CROSS:
        data.buf = ocr_cross_cur;
        data.length = sizeof(ocr_cross_cur);
        break;
    case CIDC_UPARROW:
        data.buf = ocr_up_cur;
        data.length = sizeof(ocr_up_cur);
        break;
    case CIDC_SIZE:
        data.buf = ocr_size_cur;
        data.length = sizeof(ocr_size_cur);
        break;
    case CIDC_SIZEALL:
        data.buf = ocr_sizeall_cur;
        data.length = sizeof(ocr_sizeall_cur);
        break;
    case CIDC_ICON:
        data.buf = ocr_icon_cur;
        data.length = sizeof(ocr_icon_cur);
        break;
    case CIDC_SIZENWSE:
        data.buf = ocr_sizenwse_cur;
        data.length = sizeof(ocr_sizenwse_cur);
        break;
    case CIDC_SIZENESW:
        data.buf = ocr_sizenesw_cur;
        data.length = sizeof(ocr_sizenesw_cur);
        break;
    case CIDC_SIZEWE:
        data.buf = ocr_sizewe_cur;
        data.length = sizeof(ocr_sizewe_cur);
        break;
    case CIDC_SIZENS:
        data.buf = ocr_sizens_cur;
        data.length = sizeof(ocr_sizens_cur);
        break;
    case CIDC_HAND:
        data.buf = ocr_hand_cur;
        data.length = sizeof(ocr_hand_cur);
        break;
    case CIDC_HELP:
        data.buf = ocr_help_cur;
        data.length = sizeof(ocr_help_cur);
        break;
    case CIDC_APPSTARTING:
        data.buf = ocr_appstarting_cur;
        data.length = sizeof(ocr_appstarting_cur);
        break;
    default:
        ret = false;
        break;
    }
    return ret;
}
#endif /* !__EMSCRIPTEN__ */

CursorMgr::CursorMgr()
{
}

CursorMgr::~CursorMgr()
{
    /* DestroyIcon() refuses to free a cursor that is still listed here (the
     * isStdCursor guard implements the Windows "shared system cursor" rule),
     * so calling it entry by entry while the map is populated destroys
     * nothing and the following clear() orphans every object.  Take the whole
     * cache out under the lock first: the guard then sees an empty map and the
     * bitmaps and icon objects really are released. */
    std::map<WORD, HCURSOR> cursors;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        cursors.swap(m_stdCursor);
    }
    for (auto it : cursors)
    {
        DestroyIcon((HICON)it.second);
    }
}

HCURSOR CursorMgr::loadCursor(LPCSTR lpCursorName)
{
    return s_cursorMgr()._LoadCursor(lpCursorName);
}

void SetCursorID(HICON hIcon, WORD cursorId);
HCURSOR CursorMgr::_LoadCursor(LPCSTR lpCursorName)
{
    std::unique_lock<std::mutex> lock(m_mutex);
    HCURSOR ret = 0;
    if (IS_INTRESOURCE(lpCursorName))
    {
        WORD wId = (WORD)(ULONG_PTR)lpCursorName;
        if (m_stdCursor.find(wId) != m_stdCursor.end())
            return m_stdCursor[wId];
#ifdef __EMSCRIPTEN__
        /* The wasm host owns the visible pointer (CSS cursor). The canvas2d
         * SConnection only stores the cursor handle, so skip the embedded
         * .cur bitmaps and return a lightweight tagged icon object. */
        HICON__ *pIcon = new HICON__();
        pIcon->fIcon = FALSE;
        ret = (HCURSOR)pIcon;
#else
        CData data;
        if (!getStdCursorCData(wId, data))
        {
            getStdCursorCData(CIDC_ARROW, data);
        }
        ret = (HCURSOR)LoadImageBuf((PBYTE)data.buf, data.length, IMAGE_CURSOR, 0, 0, LR_DEFAULTSIZE | LR_DEFAULTCOLOR);
        if (!ret)
        {
            /* platform without cursor rendering (e.g. FreeRTOS framebuffer
             * bridge): degrade gracefully instead of asserting */
            return 0;
        }
#endif
        SetCursorID((HICON)ret, wId);
        m_stdCursor.insert(std::make_pair(wId, ret));
    }
    else
    {
        ret = (HCURSOR)LoadImageA(0, lpCursorName, IMAGE_CURSOR, 0, 0, LR_LOADFROMFILE | LR_DEFAULTSIZE | LR_DEFAULTCOLOR);
    }
    return ret;
}

BOOL CursorMgr::destroyCursor(HCURSOR cursor)
{
    return s_cursorMgr()._DestroyCursor(cursor);
}

BOOL CursorMgr::isStdCursor(HCURSOR cursor)
{
    if (!cursor)
        return FALSE;
    return s_cursorMgr()._IsStdCursor(cursor);
}

BOOL CursorMgr::_IsStdCursor(HCURSOR cursor)
{
    std::unique_lock<std::mutex> lock(m_mutex);
    for (auto it : m_stdCursor)
    {
        if (cursor == it.second)
            return TRUE;
    }
    return FALSE;
}

BOOL CursorMgr::_DestroyCursor(HCURSOR cursor)
{
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        // look for sys cursor
        for (auto it : m_stdCursor)
        {
            if (cursor == it.second)
                return FALSE;
        }
    }
    DestroyIcon((HICON)cursor);
    return TRUE;
}
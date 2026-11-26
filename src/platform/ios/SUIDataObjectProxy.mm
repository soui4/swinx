#include "SUIDataObjectProxy.h"
#include <shlobj.h>
#include <log.h>
#include <tostring.h>
#include "atoms.h"
#define kLogTag "SUIDataObjectProxy"


SUIDataObjectProxy::SUIDataObjectProxy(UIPasteboard *pasteboard)
    : m_pasteboard(pasteboard)
{
}

SUIDataObjectProxy::~SUIDataObjectProxy()
{
}

HRESULT SUIDataObjectProxy::GetData(FORMATETC *pformatetcIn, STGMEDIUM *pmedium)
{
    if (!pformatetcIn || !pmedium)
        return DV_E_FORMATETC;
    if (QueryGetData(pformatetcIn) != S_OK)
        return DV_E_FORMATETC;

    @autoreleasepool {
        switch (pformatetcIn->cfFormat) {
        case CF_TEXT:
        case CF_UNICODETEXT: {
            NSString *str = m_pasteboard.string;
            if (!str) {
                // 没有字符串时，把拖拽中的文件 URL 按行拼接（与 cocoa 行为一致）
                NSArray<NSURL *> *urls = m_pasteboard.URLs;
                if (urls.count > 0) {
                    NSMutableArray<NSString *> *paths = [NSMutableArray array];
                    for (NSURL *url in urls) {
                        if (url.isFileURL)
                            [paths addObject:url.path];
                    }
                    if (paths.count > 0)
                        str = [paths componentsJoinedByString:@"\n"];
                }
            }
            if (!str)
                return DV_E_FORMATETC;
            const char *utf8 = [str UTF8String];
            if (!utf8)
                return DV_E_FORMATETC;
            size_t len = strlen(utf8);
            if (pformatetcIn->cfFormat == CF_TEXT) {
                // 文本缓冲必须带 NUL 终止，调用方按 C 字符串处理
                pmedium->hGlobal = GlobalAlloc(GMEM_MOVEABLE, len + 1);
                if (!pmedium->hGlobal)
                    return E_OUTOFMEMORY;
                char *dst = (char *)GlobalLock(pmedium->hGlobal);
                memcpy(dst, utf8, len);
                dst[len] = '\0';
                GlobalUnlock(pmedium->hGlobal);
            } else {
                std::wstring wstr;
                towstring(utf8, (int)len, wstr);
                size_t bytes = (wstr.length() + 1) * sizeof(wchar_t);
                pmedium->hGlobal = GlobalAlloc(GMEM_MOVEABLE, bytes);
                if (!pmedium->hGlobal)
                    return E_OUTOFMEMORY;
                wchar_t *dst = (wchar_t *)GlobalLock(pmedium->hGlobal);
                memcpy(dst, wstr.c_str(), bytes);
                GlobalUnlock(pmedium->hGlobal);
            }
            pmedium->tymed = TYMED_HGLOBAL;
            pmedium->pUnkForRelease = NULL;
            return S_OK;
        }
        default: {
            NSString *type = getPasteboardType(pformatetcIn->cfFormat);
            if (!type)
                return DV_E_FORMATETC;
            NSData *data = [m_pasteboard dataForPasteboardType:type];
            if (!data)
                return DV_E_FORMATETC;
            pmedium->hGlobal = GlobalAlloc(GMEM_MOVEABLE, [data length]);
            if (!pmedium->hGlobal)
                return E_OUTOFMEMORY;
            void *dst = GlobalLock(pmedium->hGlobal);
            memcpy(dst, [data bytes], [data length]);
            GlobalUnlock(pmedium->hGlobal);
            pmedium->tymed = TYMED_HGLOBAL;
            pmedium->pUnkForRelease = NULL;
            return S_OK;
        }
        }
    }
}

HRESULT SUIDataObjectProxy::EnumFormatEtc(
        DWORD dwDirection,
        __RPC__deref_out_opt IEnumFORMATETC** ppenumFormatEtc){

        if (dwDirection != DATADIR_GET) {
            return E_NOTIMPL;
        }
        FORMATETC rgfmtetc[] = {
            { CF_TEXT, NULL, DVASPECT_CONTENT, -1, TYMED_HGLOBAL },
            { CF_UNICODETEXT, NULL, DVASPECT_CONTENT, -1, TYMED_HGLOBAL },
        };
        return SHCreateStdEnumFmtEtc(ARRAYSIZE(rgfmtetc), rgfmtetc, ppenumFormatEtc);
    }

HRESULT WINAPI SUIDataObjectProxy::QueryGetData(
        __RPC__in_opt FORMATETC *pformatetc)
    {
    if (!pformatetc)
        return DV_E_FORMATETC;
    if (!(pformatetc->tymed & TYMED_HGLOBAL))
        return DV_E_FORMATETC;
    @autoreleasepool{
        switch(pformatetc->cfFormat){
            case CF_TEXT:
            case CF_UNICODETEXT:
            {
                if(m_pasteboard.string != nil)
                    return S_OK;
                return m_pasteboard.URLs.count > 0 ? S_OK : DV_E_FORMATETC;
            }
            default:
                {
                    NSArray *types = [m_pasteboard pasteboardTypes];
                    NSString *type = getPasteboardType(pformatetc->cfFormat);
                    if(type && [types containsObject:type])
                        return S_OK;
                }
                break;
        }
        return DV_E_FORMATETC;
    }
    }

NSString *SUIDataObjectProxy::getPasteboardType(UINT uFormat)
{
  switch (uFormat) {
  case CF_TEXT:
    return UIPasteboardTypeAutomatic;
  case CF_BITMAP:
//    return UIPasteboardTypePNG;
  default:
    return [NSString stringWithFormat:@"com.swinx.clipboard.format.%d", uFormat];
  }
}

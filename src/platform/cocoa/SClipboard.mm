#import <Cocoa/Cocoa.h>
#include "SClipboard.h"
#include <windows.h>
#include <vector>
#include <log.h>
#include "atoms.h"
#include "ctypes.h"
#include "sysapi.h"
#include "SNsDataObjectProxy.h"
#include "SwinxUtils.h"
#define kLogTag "SClipboard"
#include "tostring.h"
using namespace swinx;

class SMimeEnumFORMATETC : public SUnkImpl<IEnumFORMATETC> {
  SMimeData *m_mimeData;
  ULONG m_iFmt;

public:
  SMimeEnumFORMATETC(SMimeData *mimeData) : m_mimeData(mimeData), m_iFmt(0) {
    mimeData->lock();
  }
  ~SMimeEnumFORMATETC(){
    m_mimeData->unlock();
  }

  HRESULT STDMETHODCALLTYPE Next(
      /* [in] */ ULONG celt,
      /* [annotation] */
      _Out_writes_to_(celt, *pceltFetched) FORMATETC *rgelt,
      /* [annotation] */
      _Out_opt_ ULONG *pceltFetched) override {
        auto data = m_mimeData->formatedData();
    if (m_iFmt + celt > data.size())
      return E_UNEXPECTED;
    if (pceltFetched)
      *pceltFetched = m_iFmt;
    auto it = data.begin();
    ULONG i = 0;
    while (i < m_iFmt) {
      it++;
      i++;
    }
    for (ULONG j = 0; j < celt; j++) {
      rgelt[j].cfFormat = (*it)->fmt;
      rgelt[j].tymed = TYMED_HGLOBAL;
      it++;
    }
    m_iFmt += celt;
    return S_OK;
  }

  virtual HRESULT STDMETHODCALLTYPE Skip(/* [in] */ ULONG celt) override {
    m_iFmt += celt;
    return S_OK;
  }

  virtual HRESULT STDMETHODCALLTYPE Reset(void) override {
    m_iFmt = 0;
    return S_OK;
  }

  virtual HRESULT STDMETHODCALLTYPE
  Clone(/* [out] */ __RPC__deref_out_opt IEnumFORMATETC **ppenum) override {
    return E_NOTIMPL;
  }

  IUNKNOWN_BEGIN(IEnumFORMATETC)
  IUNKNOWN_END()
};

//-----------------------------------------------------------------------------
SMimeData::SMimeData() { m_fmtEnum = new SMimeEnumFORMATETC(this); }

SMimeData::~SMimeData() {
  clear();
  m_fmtEnum->Release();
}

void SMimeData::clear() {
  std::unique_lock<std::recursive_mutex> lock(m_mutex);
  for (auto it : m_lstData) {
    delete it;
  }
  m_lstData.clear();
  SLOG_STMD() << "clear mimedata";
}

bool SMimeData::isEmpty() const{
    std::unique_lock<std::recursive_mutex> lock(m_mutex);
    return m_lstData.empty();
}



HRESULT SMimeData::QueryGetData(FORMATETC *pformatetc) {
  std::unique_lock<std::recursive_mutex> lock(m_mutex);
  @autoreleasepool {
    CLIPFORMAT cf = pformatetc->cfFormat;
    if(cf == CF_UNICODETEXT){
      cf = CF_TEXT;
    }
    NSPasteboardType type = SNsDataObjectProxy::getPasteboardType(cf);
    if (!type) {
      return DV_E_FORMATETC;
    }
    NSPasteboard *pasteboard = [NSPasteboard generalPasteboard];
    if ([[pasteboard types] containsObject:type]) {
      return S_OK;
    }
    return DV_E_FORMATETC;
  }
}

HRESULT SMimeData::GetData(FORMATETC *pformatetcIn, STGMEDIUM *pmedium) {
  std::unique_lock<std::recursive_mutex> lock(m_mutex);

  if (pformatetcIn->cfFormat == CF_UNICODETEXT) {
    // 用局部副本递归取 CF_TEXT，避免改写调用方传入的 FORMATETC。
    FORMATETC fmtText = *pformatetcIn;
    fmtText.cfFormat = CF_TEXT;
    HRESULT hr = GetData(&fmtText, pmedium);
    if (hr != S_OK)
      return hr;

    // CF_TEXT 分支负责补 NUL 终止；这里按缓冲区实际大小转换，
    // 不能用 strlen：NSPasteboard 返回的 UTF-8 字节原本没有终止符，
    // 历史实现对恰好 [data length] 的分配做 strlen 会越界读。
    const char *pData = (const char *)GlobalLock(pmedium->hGlobal);
    size_t len = GlobalSize(pmedium->hGlobal);
    if (len > 0 && pData[len - 1] == '\0')
      len--;
    std::wstring wstr;
    towstring(pData, (int)len, wstr);
    GlobalUnlock(pmedium->hGlobal);

    HGLOBAL hWide = GlobalReAlloc(pmedium->hGlobal,
                                  (wstr.length() + 1) * sizeof(wchar_t),
                                  GMEM_MOVEABLE);
    if (!hWide)
      return E_OUTOFMEMORY;
    pmedium->hGlobal = hWide;
    wchar_t *dst = (wchar_t *)GlobalLock(hWide);
    memcpy(dst, wstr.c_str(), (wstr.length() + 1) * sizeof(wchar_t));
    GlobalUnlock(hWide);
    pmedium->tymed = TYMED_HGLOBAL;
    return hr;
  } else {
    if (pformatetcIn->tymed != TYMED_HGLOBAL)
      return DV_E_TYMED;
    @autoreleasepool {
      NSPasteboardType type =
          SNsDataObjectProxy::getPasteboardType(pformatetcIn->cfFormat);
      if (!type) {
        return DV_E_FORMATETC;
      }
      NSPasteboard *pasteboard = [NSPasteboard generalPasteboard];
      if ([[pasteboard types] containsObject:type]) {
        NSData *data = [pasteboard dataForType:type];
        if (data) {
          // NSPasteboard 的文本字节不保证以 NUL 结尾，而调用方（richedit 的
          // TextHGlobalAtoW 等）按 C 字符串处理；文本格式补终止符，
          // 二进制格式保持原始长度。
          size_t extra = (pformatetcIn->cfFormat == CF_TEXT) ? 1 : 0;
          pmedium->hGlobal = GlobalAlloc(GMEM_MOVEABLE, [data length] + extra);
          if (!pmedium->hGlobal)
            return E_OUTOFMEMORY;
          void *buf = GlobalLock(pmedium->hGlobal);
          memcpy(buf, [data bytes], [data length]);
          if (extra)
            ((char *)buf)[[data length]] = '\0';
          GlobalUnlock(pmedium->hGlobal);
          pmedium->tymed = TYMED_HGLOBAL;
          return S_OK;
        }
      }
      return DV_E_FORMATETC;
    }
  }
}

HRESULT SMimeData::GetDataHere(FORMATETC *pformatetc, STGMEDIUM *pmedium) {
  for (auto it : m_lstData) {
    if (it->fmt == pformatetc->cfFormat && pformatetc->tymed == TYMED_HGLOBAL) {
      assert(pmedium->hGlobal);
      const void *src = GlobalLock(it->data);
      void *dst = GlobalLock(pmedium->hGlobal);
      memcpy(dst, src,
             std::min(GlobalSize(it->data), GlobalSize(pmedium->hGlobal)));
      GlobalUnlock(it->data);
      GlobalUnlock(pmedium->hGlobal);
      pmedium->tymed = TYMED_HGLOBAL;
      return S_OK;
    }
  }
  return DV_E_FORMATETC;
}

void SMimeData::flush() {
  std::unique_lock<std::recursive_mutex> lock(m_mutex);
  @autoreleasepool {
    NSPasteboard *pasteboard = [NSPasteboard generalPasteboard];
    [pasteboard clearContents];
    for (auto it : m_lstData) {
      NSPasteboardType type = SNsDataObjectProxy::getPasteboardType(it->fmt);
      if (!type || !it->data) {
        continue;
      }
      // HGLOBAL 中的文本按 C 字符串约定可能带尾部 NUL，发布到 NSPasteboard
      // 前去掉，避免其它程序读到多余字节。
      size_t size = GlobalSize(it->data);
      const char *bytes = (const char *)GlobalLock(it->data);
      if (it->fmt == CF_TEXT && size > 0 && bytes[size - 1] == '\0')
        size--;
      NSData *data = [NSData dataWithBytes:bytes length:size];
      GlobalUnlock(it->data);
      [pasteboard setData:data forType:type];
    }
    clear();
  }
}

void SMimeData::set(FormatedData *data) {
  std::unique_lock<std::recursive_mutex> lock(m_mutex);
  for (auto it = m_lstData.begin(); it != m_lstData.end(); it++) {
    if ((*it)->fmt == data->fmt) {
      delete *it;
      m_lstData.erase(it);
      break;
    }
  }
  m_lstData.push_back(data);
  SLOG_STMI() << "SMimeData::set,format=" << data->fmt
              << " format size=" << m_lstData.size();
}

HRESULT SMimeData::SetData(FORMATETC *pformatetc, STGMEDIUM *pmedium,
                           BOOL fRelease) {
  if (pmedium->tymed != TYMED_HGLOBAL)
    return DV_E_TYMED;
  FormatedData *pdata = new FormatedData;
  pdata->fmt = pformatetc->cfFormat;
  if(pdata->fmt == CF_UNICODETEXT){
      //convert to utf8
      pdata->fmt = CF_TEXT;
      const wchar_t *src = (const wchar_t*)GlobalLock(pmedium->hGlobal);
      // GlobalSize 含尾部 NUL 与堆对齐余量，先按 NUL 截断再转换，
      // 避免把余量写进系统剪贴板文本。
      size_t cap = GlobalSize(pmedium->hGlobal)/sizeof(wchar_t);
      size_t len = 0;
      while (len < cap && src[len] != 0)
        len++;
      std::string strU8;
      tostring(src,(int)len,strU8);
      pdata->data = GlobalAlloc(0, strU8.size());
      void *dst = GlobalLock(pdata->data);
      memcpy(dst, strU8.c_str(), strU8.size());
      GlobalUnlock(pdata->data);
      GlobalUnlock(pmedium->hGlobal);
      if(fRelease){
        GlobalFree(pmedium->hGlobal);
      }
  }else{
    if (fRelease) {
      pdata->data = pmedium->hGlobal;
    } else {
      pdata->data = GlobalAlloc(0, GlobalSize(pmedium->hGlobal));
      void *dst = GlobalLock(pdata->data);
      const void *src = GlobalLock(pmedium->hGlobal);
      memcpy(dst, src, GlobalSize(pdata->data));
      GlobalUnlock(pdata->data);
      GlobalUnlock(pmedium->hGlobal);
    }
  }
  set(pdata);
  return S_OK;
}

HRESULT SMimeData::EnumFormatEtc(DWORD dwDirection,
                                 IEnumFORMATETC **ppenumFormatEtc) {
  if (dwDirection == DATADIR_GET) {
    *ppenumFormatEtc = m_fmtEnum;
    m_fmtEnum->Reset();
    m_fmtEnum->AddRef();
    return S_OK;
  }
  return E_NOTIMPL;
}

SClipboard::SClipboard()
    : m_lastPasteboardChange(0),
      m_owner(0), m_bOpen(FALSE), m_bModified(FALSE), m_doClip(NULL),
      m_doExClip(NULL) {
  @autoreleasepool {
    m_lastPasteboardChange = [[NSPasteboard generalPasteboard] changeCount];
  }
  m_doClip = new SMimeData();
}

SClipboard::~SClipboard() {
  if (getClipboardOwner() == m_owner) {
    emptyClipboard();
  }
  m_doClip->Release();
  m_doClip = NULL;
  if (m_doExClip) {
    m_doExClip->Release();
    m_doExClip = NULL;
  }
  m_owner = 0;
}

HWND SClipboard::getClipboardOwner() const { return m_owner; }

BOOL SClipboard::emptyClipboard() {
  if (!m_bOpen)
    return FALSE;
  std::unique_lock<std::recursive_mutex> lock(m_mutex);
  if (m_doExClip) {
    m_doExClip->Release();
    m_doExClip = NULL;
  }
  m_doClip->clear();
  m_bModified = TRUE;
  return TRUE;
}

BOOL SClipboard::isCurrentClipboard(IDataObject *pDo) {
  std::unique_lock<std::recursive_mutex> lock(m_mutex);

  if (m_doExClip)
    return pDo == m_doExClip;
  return pDo == m_doClip;
}

IDataObject *SClipboard::getDataObject() {
  std::unique_lock<std::recursive_mutex> lock(m_mutex);
  IDataObject *ret = m_doExClip ? m_doExClip : m_doClip;
  ret->AddRef();
  return ret;
}

BOOL SClipboard::setDataObject(IDataObject *pDo) {
  std::unique_lock<std::recursive_mutex> lock(m_mutex);
  if (!m_bOpen)
    return FALSE;
  if (m_doExClip) {
    m_doExClip->Release();
    m_doExClip = NULL;
  }
  m_doExClip = pDo;
  if (m_doExClip) {
    m_doExClip->AddRef();
  }
  m_bModified = TRUE;
  return TRUE;
}

void SClipboard::flushClipboard() {
  std::unique_lock<std::recursive_mutex> lock(m_mutex);
  if (m_doExClip) {
    // copy extenal dataobject to internal dataobject
    m_doClip->clear();
    IEnumFORMATETC *enum_fmt;
    HRESULT hr = m_doExClip->EnumFormatEtc(DATADIR_GET, &enum_fmt);
    if (FAILED(hr))
      return;
    FORMATETC fmt;
    while (enum_fmt->Next(1, &fmt, NULL) == S_OK) {
      STGMEDIUM storage = {0};
      hr = m_doExClip->GetData(&fmt, &storage);
      if (hr == S_OK) {
        m_doClip->SetData(&fmt, &storage, FALSE);
      }
    }
    enum_fmt->Release();

    m_doExClip->Release();
    m_doExClip = NULL;
  }
  m_doClip->flush();
  // 本地写入已经通过 SConnection::EmptyClipboard / SetClipboardData 通知过，
  // 同步基线避免 pollExternalChange 把它重复当成外部变化。
  m_lastPasteboardChange = [[NSPasteboard generalPasteboard] changeCount];
}

void SClipboard::pollExternalChange() {
  @autoreleasepool {
    long change = [[NSPasteboard generalPasteboard] changeCount];
    if (change != m_lastPasteboardChange) {
      m_lastPasteboardChange = change;
      swinx_notify_clipboard_changed();
    }
  }
}

bool SClipboard::hasFormat(UINT format) {
  @autoreleasepool {
    if(format == CF_UNICODETEXT)
      format = CF_TEXT;
    NSPasteboardType type = SNsDataObjectProxy::getPasteboardType(format);
    if (!type)
      return FALSE;
    NSPasteboard *pasteboard = [NSPasteboard generalPasteboard];
    return [[pasteboard types] containsObject:type];
  }
}

HANDLE SClipboard::getClipboardData(UINT uFormat) {
  FORMATETC formatetcIn;
  STGMEDIUM medium = {0};
  formatetcIn.cfFormat = uFormat;
  formatetcIn.tymed = TYMED_HGLOBAL;
  HRESULT hr = m_doClip->GetData(&formatetcIn, &medium);
  if (hr != S_OK)
    return NULL;
  return medium.hGlobal;
}

HANDLE SClipboard::setClipboardData(UINT uFormat, HANDLE hMem) {
  if (!m_bOpen) {
    GlobalFree(hMem);
    return 0;
  }
  // NULL 句柄表示延迟渲染格式（Windows 惯用法），NSPasteboard 无法支持，
  // 丢弃该格式，避免写出空的自定义类型导致 IsClipboardFormatAvailable 误判。
  if (!hMem)
    return hMem;
  if (uFormat == CF_UNICODETEXT) {
    // convert to utf8
    const wchar_t *src = (const wchar_t *)GlobalLock(hMem);
    // GlobalSize 可能包含尾部 NUL 甚至堆对齐余量，先按 NUL 截断，
    // 否则会把余量当成正文写进系统剪贴板。
    size_t cap = GlobalSize(hMem) / sizeof(wchar_t);
    size_t len = 0;
    while (len < cap && src[len] != 0)
      len++;
    std::string str;
    tostring(src, (int)len, str);
    GlobalUnlock(hMem);
    HGLOBAL hNew = GlobalReAlloc(hMem, str.length() + 1, GMEM_MOVEABLE);
    if (!hNew)
      return 0;
    hMem = hNew;
    char *buf = (char *)GlobalLock(hMem);
    memcpy(buf, str.c_str(), str.length());
    buf[str.length()] = '\0';
    GlobalUnlock(hMem);
    uFormat = CF_TEXT;
  }
  FORMATETC formatetc = {(CLIPFORMAT)uFormat, nullptr, 0, 0,
                         TYMED_HGLOBAL}; // Pointer to the FORMATETC structure
  STGMEDIUM medium={0};
  medium.hGlobal = hMem;
  medium.tymed = TYMED_HGLOBAL;
  m_doClip->SetData(&formatetc, &medium, TRUE);
  m_bModified = TRUE;
  return hMem;
}

BOOL SClipboard::openClipboard(HWND hWndNewOwner) {
  m_mutex.lock();
  if (m_bOpen)
  {
    m_mutex.unlock();
    return FALSE;
  }
  m_bOpen = TRUE;
  m_bModified = FALSE;
  m_owner = hWndNewOwner;
  return TRUE;
}

BOOL SClipboard::closeClipboard() {
  if (!m_bOpen)
    return FALSE;
  if(m_bModified)
  {
    flushClipboard();
  }
  m_bOpen = FALSE;
  m_bModified = FALSE;
  m_owner = NULL;
  m_mutex.unlock();
  return TRUE;
}

UINT SClipboard::RegisterClipboardFormatA(LPCSTR pszName) {
  return SAtoms::registerAtom(pszName) + CF_MAX;
}

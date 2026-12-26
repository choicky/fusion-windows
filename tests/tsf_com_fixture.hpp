#pragma once

#include <msctf.h>

#include <stdexcept>
#include <utility>

namespace fusion::test::tsf_fixture {

inline void require(bool value, const char *message) {
  if (!value)
    throw std::runtime_error(message);
}

// Fixture-owned COM objects. The fixture outlives references held by the registry.
template <typename Interface> class TestCom : public Interface {
public:
  STDMETHODIMP QueryInterface(REFIID iid, void **out) override {
    *out = nullptr;
    if (iid != IID_IUnknown && iid != __uuidof(Interface))
      return E_NOINTERFACE;
    *out = static_cast<Interface *>(this);
    AddRef();
    return S_OK;
  }
  STDMETHODIMP_(ULONG) AddRef() override { return ++references; }
  STDMETHODIMP_(ULONG) Release() override { return --references; }

  ULONG references = 1;
};

template <typename Interface> HRESULT get(Interface *value, Interface **out) {
  *out = value;
  if (!value)
    return S_FALSE;
  value->AddRef();
  return S_OK;
}

class ContextEnumeration final : public TestCom<IEnumTfContexts> {
public:
  ITfContext *next = nullptr;
  ITfContext *below = nullptr;
  STDMETHODIMP Next(ULONG count, ITfContext **out, ULONG *fetched) override {
    require(count == 1, "fixture enumerates one stack member at a time");
    *fetched = next ? 1 : 0;
    return get(std::exchange(next, std::exchange(below, nullptr)), out);
  }
  STDMETHODIMP Clone(IEnumTfContexts **) override { return E_NOTIMPL; }
  STDMETHODIMP Reset() override { return E_NOTIMPL; }
  STDMETHODIMP Skip(ULONG) override { return E_NOTIMPL; }
};

class Document final : public TestCom<ITfDocumentMgr> {
public:
  ITfContext *member = nullptr;
  ITfContext *below = nullptr;
  STDMETHODIMP GetTop(ITfContext **out) override { return get(member, out); }
  STDMETHODIMP GetBase(ITfContext **out) override { return get(below ? below : member, out); }
  STDMETHODIMP EnumContexts(IEnumTfContexts **out) override {
    enumeration_.next = member;
    enumeration_.below = below;
    return get<IEnumTfContexts>(&enumeration_, out);
  }
  STDMETHODIMP CreateContext(TfClientId, DWORD, IUnknown *, ITfContext **,
                             TfEditCookie *) override { return E_NOTIMPL; }
  STDMETHODIMP Push(ITfContext *) override { return E_NOTIMPL; }
  STDMETHODIMP Pop(DWORD) override { return E_NOTIMPL; }

private:
  ContextEnumeration enumeration_;
};

class Context : public TestCom<ITfContext> {
public:
  explicit Context(Document &document) : document_(&document) { document.member = this; }
  STDMETHODIMP GetDocumentMgr(ITfDocumentMgr **out) override {
    return get<ITfDocumentMgr>(document_, out);
  }
  STDMETHODIMP RequestEditSession(TfClientId, ITfEditSession *, DWORD, HRESULT *) override {
    return E_NOTIMPL;
  }
  STDMETHODIMP InWriteSession(TfClientId, BOOL *) override { return E_NOTIMPL; }
  STDMETHODIMP GetSelection(TfEditCookie, ULONG, ULONG, TF_SELECTION *, ULONG *) override {
    return E_NOTIMPL;
  }
  STDMETHODIMP SetSelection(TfEditCookie, ULONG, const TF_SELECTION *) override {
    return E_NOTIMPL;
  }
  STDMETHODIMP GetStart(TfEditCookie, ITfRange **) override { return E_NOTIMPL; }
  STDMETHODIMP GetEnd(TfEditCookie, ITfRange **) override { return E_NOTIMPL; }
  STDMETHODIMP GetActiveView(ITfContextView **) override { return E_NOTIMPL; }
  STDMETHODIMP EnumViews(IEnumTfContextViews **) override { return E_NOTIMPL; }
  STDMETHODIMP GetStatus(TF_STATUS *) override { return E_NOTIMPL; }
  STDMETHODIMP GetProperty(REFGUID, ITfProperty **) override { return E_NOTIMPL; }
  STDMETHODIMP GetAppProperty(REFGUID, ITfReadOnlyProperty **) override { return E_NOTIMPL; }
  STDMETHODIMP TrackProperties(const GUID **, ULONG, const GUID **, ULONG,
                               ITfReadOnlyProperty **) override { return E_NOTIMPL; }
  STDMETHODIMP EnumProperties(IEnumTfProperties **) override { return E_NOTIMPL; }
  STDMETHODIMP CreateRangeBackup(TfEditCookie, ITfRange *, ITfRangeBackup **) override {
    return E_NOTIMPL;
  }

private:
  Document *document_;
};

class ThreadManager : public TestCom<ITfThreadMgr> {
public:
  ITfDocumentMgr *focused = nullptr;
  STDMETHODIMP GetFocus(ITfDocumentMgr **out) override { return get(focused, out); }
  STDMETHODIMP Activate(TfClientId *) override { return E_NOTIMPL; }
  STDMETHODIMP Deactivate() override { return E_NOTIMPL; }
  STDMETHODIMP CreateDocumentMgr(ITfDocumentMgr **) override { return E_NOTIMPL; }
  STDMETHODIMP EnumDocumentMgrs(IEnumTfDocumentMgrs **) override { return E_NOTIMPL; }
  STDMETHODIMP SetFocus(ITfDocumentMgr *) override { return E_NOTIMPL; }
  STDMETHODIMP AssociateFocus(HWND, ITfDocumentMgr *, ITfDocumentMgr **) override {
    return E_NOTIMPL;
  }
  STDMETHODIMP IsThreadFocus(BOOL *) override { return E_NOTIMPL; }
  STDMETHODIMP GetFunctionProvider(REFCLSID, ITfFunctionProvider **) override { return E_NOTIMPL; }
  STDMETHODIMP EnumFunctionProviders(IEnumTfFunctionProviders **) override { return E_NOTIMPL; }
  STDMETHODIMP GetGlobalCompartment(ITfCompartmentMgr **) override { return E_NOTIMPL; }
};

class Composition final : public TestCom<ITfComposition> {
public:
  STDMETHODIMP GetRange(ITfRange **) override { return E_NOTIMPL; }
  STDMETHODIMP ShiftStart(TfEditCookie, ITfRange *) override { return E_NOTIMPL; }
  STDMETHODIMP ShiftEnd(TfEditCookie, ITfRange *) override { return E_NOTIMPL; }
  STDMETHODIMP EndComposition(TfEditCookie) override { return E_NOTIMPL; }
};

} // namespace fusion::test::tsf_fixture

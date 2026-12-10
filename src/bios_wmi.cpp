// SPDX-License-Identifier: GPL-3.0-only
// HP BIOS calls through the WMI-ACPI mapper that ships with Windows
// (wmiacpi.sys). The hpqBIntM and hpqBEvnt classes are described by the
// laptop's own firmware, so no HP software is involved.
#include <windows.h>
#include <comdef.h>
#include <wbemidl.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstring>

#include "windows_hal.h"

using Microsoft::WRL::ComPtr;

namespace omen {
namespace {

struct ComScope {
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ~ComScope() {
        if (SUCCEEDED(hr)) CoUninitialize();
    }
};

// Each thread that touches WMI stays in the MTA for its lifetime.
void ensureCom() { thread_local ComScope scope; }

struct Variant : VARIANT {
    Variant() { VariantInit(this); }
    ~Variant() { VariantClear(this); }
};

ComPtr<IWbemServices> connectRootWmi() {
    ensureCom();
    ComPtr<IWbemLocator> locator;
    if (FAILED(CoCreateInstance(CLSID_WbemLocator, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&locator))))
        return nullptr;
    ComPtr<IWbemServices> services;
    if (FAILED(locator->ConnectServer(_bstr_t(L"ROOT\\WMI"), nullptr, nullptr, nullptr, 0, nullptr, nullptr,
                                      &services)))
        return nullptr;
    if (FAILED(CoSetProxyBlanket(services.Get(), RPC_C_AUTHN_WINNT, RPC_C_AUTHZ_NONE, nullptr,
                                 RPC_C_AUTHN_LEVEL_PKT_PRIVACY, RPC_C_IMP_LEVEL_IMPERSONATE, nullptr, EOAC_NONE)))
        return nullptr;
    return services;
}

bool putBytes(IWbemClassObject* obj, const wchar_t* name, const void* data, size_t len) {
    Variant v;
    SAFEARRAY* array = SafeArrayCreateVector(VT_UI1, 0, ULONG(len));
    if (!array) return false;
    v.vt = VT_ARRAY | VT_UI1;
    v.parray = array;
    void* raw = nullptr;
    if (FAILED(SafeArrayAccessData(array, &raw))) return false;
    std::memcpy(raw, data, len);
    SafeArrayUnaccessData(array);
    return SUCCEEDED(obj->Put(name, 0, &v, 0));
}

bool putUint(IWbemClassObject* obj, const wchar_t* name, uint32_t value) {
    Variant v;
    v.vt = VT_I4;
    v.lVal = LONG(value);
    return SUCCEEDED(obj->Put(name, 0, &v, 0));
}

bool getUint(IWbemClassObject* obj, const wchar_t* name, uint32_t& out) {
    Variant v;
    if (FAILED(obj->Get(name, 0, &v, nullptr, nullptr))) return false;
    if (v.vt == VT_NULL || FAILED(VariantChangeType(&v, &v, 0, VT_UI4))) return false;
    out = v.ulVal;
    return true;
}

class WmiBios : public IBios {
public:
    bool open() {
        services_ = connectRootWmi();
        if (!services_) return false;
        ComPtr<IEnumWbemClassObject> rows;
        if (FAILED(services_->ExecQuery(_bstr_t(L"WQL"), _bstr_t(L"SELECT * FROM hpqBIntM"),
                                        WBEM_FLAG_FORWARD_ONLY | WBEM_FLAG_RETURN_IMMEDIATELY, nullptr, &rows)))
            return false;
        ComPtr<IWbemClassObject> instance;
        ULONG count = 0;
        if (FAILED(rows->Next(10000, 1, &instance, &count)) || count != 1) return false;
        Variant path;
        if (FAILED(instance->Get(L"__PATH", 0, &path, nullptr, nullptr)) || path.vt != VT_BSTR) return false;
        path_ = path.bstrVal;
        return SUCCEEDED(services_->GetObject(_bstr_t(L"hpqBIntM"), 0, nullptr, &methodClass_, nullptr)) &&
               SUCCEEDED(services_->GetObject(_bstr_t(L"hpqBDataIn"), 0, nullptr, &dataClass_, nullptr));
    }

    int query(uint32_t command, uint32_t type, const void* in, size_t insize, void* out, size_t outsize) override {
        ensureCom();
        if (insize > 128 || outsize > 4096 || (insize && !in) || (outsize && !out)) return -1;
        // The method is picked by reply size.
        const wchar_t* method = outsize > 1024 ? L"hpqBIOSInt4096"
                                : outsize > 128 ? L"hpqBIOSInt1024"
                                : outsize > 4   ? L"hpqBIOSInt128"
                                : outsize > 0   ? L"hpqBIOSInt4"
                                                : L"hpqBIOSInt0";
        ComPtr<IWbemClassObject> data, signature, params;
        if (FAILED(dataClass_->SpawnInstance(0, &data))) return -1;
        static const uint8_t SIGN[4] = {'S', 'E', 'C', 'U'};
        if (!putBytes(data.Get(), L"Sign", SIGN, sizeof(SIGN)) || !putUint(data.Get(), L"Command", command) ||
            !putUint(data.Get(), L"CommandType", type) || !putUint(data.Get(), L"Size", uint32_t(insize)))
            return -1;
        if (insize && !putBytes(data.Get(), L"hpqBData", in, insize)) return -1;

        if (FAILED(methodClass_->GetMethod(method, 0, &signature, nullptr)) || !signature) return -1;
        if (FAILED(signature->SpawnInstance(0, &params))) return -1;
        Variant arg;
        arg.vt = VT_UNKNOWN;
        arg.punkVal = data.Get();
        data->AddRef();
        if (FAILED(params->Put(L"InData", 0, &arg, 0))) return -1;

        ComPtr<IWbemClassObject> result;
        if (FAILED(services_->ExecMethod(_bstr_t(path_.c_str()), _bstr_t(method), 0, nullptr, params.Get(),
                                         &result, nullptr)) ||
            !result)
            return -1;
        Variant outData;
        if (FAILED(result->Get(L"OutData", 0, &outData, nullptr, nullptr)) || outData.vt != VT_UNKNOWN) return -1;
        ComPtr<IWbemClassObject> reply;
        if (FAILED(outData.punkVal->QueryInterface(IID_PPV_ARGS(&reply)))) return -1;

        uint32_t code = 0;
        if (!getUint(reply.Get(), L"rwReturnCode", code)) return -1;
        if (code) return int(code);
        if (!outsize) return 0;

        std::memset(out, 0, outsize);
        Variant bytes;
        if (FAILED(reply->Get(L"Data", 0, &bytes, nullptr, nullptr)) || bytes.vt != (VT_ARRAY | VT_UI1)) return 0;
        LONG low = 0, high = -1;
        SafeArrayGetLBound(bytes.parray, 1, &low);
        SafeArrayGetUBound(bytes.parray, 1, &high);
        void* raw = nullptr;
        if (high >= low && SUCCEEDED(SafeArrayAccessData(bytes.parray, &raw))) {
            std::memcpy(out, raw, std::min<size_t>(outsize, size_t(high - low + 1)));
            SafeArrayUnaccessData(bytes.parray);
        }
        return 0;
    }

private:
    ComPtr<IWbemServices> services_;
    ComPtr<IWbemClassObject> methodClass_, dataClass_;
    std::wstring path_;
};

} // namespace

std::unique_ptr<IBios> openWmiBios() {
    auto bios = std::make_unique<WmiBios>();
    if (!bios->open()) return nullptr;
    return bios;
}

void watchWmiEvents(HANDLE stop, const std::function<void(uint32_t, uint32_t)>& onEvent) {
    auto services = connectRootWmi();
    if (!services) return;
    ComPtr<IEnumWbemClassObject> events;
    if (FAILED(services->ExecNotificationQuery(_bstr_t(L"WQL"), _bstr_t(L"SELECT * FROM hpqBEvnt"),
                                               WBEM_FLAG_FORWARD_ONLY | WBEM_FLAG_RETURN_IMMEDIATELY, nullptr,
                                               &events))) {
        logf("firmware hotkey events unavailable");
        return;
    }
    while (WaitForSingleObject(stop, 0) == WAIT_TIMEOUT) {
        ComPtr<IWbemClassObject> event;
        ULONG count = 0;
        HRESULT hr = events->Next(500, 1, &event, &count);
        if (FAILED(hr)) {
            logf("firmware hotkey event stream ended (0x%08lx)", static_cast<unsigned long>(hr));
            return;
        }
        if (count != 1) continue;
        uint32_t id = 0, data = 0;
        getUint(event.Get(), L"eventId", id);
        getUint(event.Get(), L"eventData", data);
        onEvent(id, data);
    }
}

} // namespace omen

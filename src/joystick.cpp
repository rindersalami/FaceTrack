#define DIRECTINPUT_VERSION 0x0800
#include "joystick.h"

#include <dinput.h>

#include <cstring>

Joysticks::~Joysticks() {
    Release();
    if (di_) di_->Release();
    di_ = nullptr;
}

bool Joysticks::Init(HWND wnd) {
    wnd_ = wnd;
    if (FAILED(DirectInput8Create(GetModuleHandleW(nullptr), DIRECTINPUT_VERSION, IID_IDirectInput8W,
                                  reinterpret_cast<void**>(&di_), nullptr)))
        return false;
    Rescan();
    return true;
}

void Joysticks::Release() {
    for (auto& d : devs_) {
        if (d.d) {
            d.d->Unacquire();
            d.d->Release();
        }
    }
    devs_.clear();
}

void Joysticks::Rescan() {
    if (!di_) return;
    Release();
    struct Ctx {
        Joysticks* self;
    } ctx{this};
    di_->EnumDevices(
        DI8DEVCLASS_GAMECTRL,
        [](LPCDIDEVICEINSTANCEW inst, LPVOID p) -> BOOL {
            Joysticks* self = static_cast<Ctx*>(p)->self;
            Dev d;
            d.guid = inst->guidInstance;
            d.name = inst->tszInstanceName;
            if (FAILED(self->di_->CreateDevice(inst->guidInstance, &d.d, nullptr))) return DIENUM_CONTINUE;
            if (FAILED(d.d->SetDataFormat(&c_dfDIJoystick2)) ||
                FAILED(d.d->SetCooperativeLevel(self->wnd_, DISCL_BACKGROUND | DISCL_NONEXCLUSIVE))) {
                d.d->Release();
                return DIENUM_CONTINUE;
            }
            d.d->Acquire();
            self->devs_.push_back(d);
            return DIENUM_CONTINUE;
        },
        &ctx, DIEDFL_ATTACHEDONLY);
    Poll();
    Poll();  // prev = cur: gerade gehaltene Knöpfe zählen nicht als "neu gedrückt"
}

void Joysticks::Poll() {
    for (auto& d : devs_) {
        std::memcpy(d.prev, d.cur, sizeof(d.cur));
        DIJOYSTATE2 st{};
        HRESULT hr = d.d->Poll();
        hr = d.d->GetDeviceState(sizeof(st), &st);
        if (hr == DIERR_INPUTLOST || hr == DIERR_NOTACQUIRED) {
            d.d->Acquire();
            hr = d.d->GetDeviceState(sizeof(st), &st);
        }
        if (FAILED(hr)) {
            std::memset(d.cur, 0, sizeof(d.cur));
            continue;
        }
        for (int i = 0; i < 128; ++i) d.cur[i] = (st.rgbButtons[i] & 0x80) ? 1 : 0;
    }
}

bool Joysticks::Down(const GUID& dev, int button) const {
    if (button < 0 || button >= 128) return false;
    for (const auto& d : devs_)
        if (IsEqualGUID(d.guid, dev)) return d.cur[button] != 0;
    return false;
}

bool Joysticks::NewPress(GUID& dev, int& button) const {
    for (const auto& d : devs_) {
        for (int i = 0; i < 128; ++i) {
            if (d.cur[i] && !d.prev[i]) {
                dev = d.guid;
                button = i;
                return true;
            }
        }
    }
    return false;
}

std::wstring Joysticks::Name(const GUID& dev) const {
    for (const auto& d : devs_)
        if (IsEqualGUID(d.guid, dev)) return d.name;
    return {};
}

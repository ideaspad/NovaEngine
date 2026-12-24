#include "windows_display_haptics.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

namespace nova::windows {

bool Win32XInputHapticsSink::Initialize() noexcept {
    if (m_setState != nullptr) {
        return true;
    }
    static constexpr const wchar_t* kCandidates[] = {
        L"xinput1_4.dll",
        L"xinput1_3.dll",
        L"xinput9_1_0.dll",
    };
    for (const wchar_t* dllName : kCandidates) {
        HMODULE mod = LoadLibraryW(dllName);
        if (mod == nullptr) {
            continue;
        }
        const FARPROC proc = GetProcAddress(mod, "XInputSetState");
        if (proc != nullptr) {
            m_module = static_cast<void*>(mod);
            m_setState = reinterpret_cast<Win32XInputSetStateFn>(proc);
            m_isTestBackend = false;
            return true;
        }
        FreeLibrary(mod);
    }
    return false;
}

void Win32XInputHapticsSink::SetBackendForTest(Win32XInputSetStateFn fn) noexcept {
    Shutdown();
    m_setState = fn;
    m_isTestBackend = (fn != nullptr);
}

void Win32XInputHapticsSink::MuteAllSlotsNow(bool forceAllSlots) noexcept {
    for (uint32_t slot = 0u; slot < pal::kMaxGamepadSlots; ++slot) {
        const bool active =
            m_lastApplied[slot].leftMotorSpeed != 0u || m_lastApplied[slot].rightMotorSpeed != 0u;
        if (!forceAllSlots && !active) {
            continue;
        }
        Win32XInputVibration zero{};
        m_lastApplied[slot] = zero;
        ++m_applyCount;
        ++m_zeroWriteCount;
        if (m_setState != nullptr) {
            m_lastError[slot] = m_setState(slot, &zero);
        } else {
            m_lastError[slot] = kWin32ErrorSuccess;
        }
    }
}

void Win32XInputHapticsSink::Shutdown() noexcept {
    if (m_setState != nullptr) {
        MuteAllSlotsNow(false);
    } else {
        for (uint32_t slot = 0u; slot < pal::kMaxGamepadSlots; ++slot) {
            m_lastApplied[slot] = {};
        }
    }
    for (uint32_t slot = 0u; slot < pal::kMaxGamepadSlots; ++slot) {
        m_slotDisconnected[slot] = false;
        m_disconnectedGeneration[slot] = 0u;
    }
    m_setState = nullptr;
    m_isTestBackend = false;
    if (m_module != nullptr) {
        FreeLibrary(static_cast<HMODULE>(m_module));
        m_module = nullptr;
    }
}

void Win32XInputHapticsSink::ApplyMotorState(uint32_t slotIndex, uint64_t deviceGeneration,
                                             pal::HapticsMotorState motors) {
    if (slotIndex >= pal::kMaxGamepadSlots) {
        return;
    }
    Win32XInputVibration vib{};
    vib.leftMotorSpeed = ConvertMotorIntensityToXInputWord(motors.lowFreqMotor);
    vib.rightMotorSpeed = ConvertMotorIntensityToXInputWord(motors.highFreqMotor);

    m_lastApplied[slotIndex] = vib;
    m_lastGeneration[slotIndex] = deviceGeneration;
    ++m_applyCount;
    if (vib.leftMotorSpeed == 0u && vib.rightMotorSpeed == 0u) {
        ++m_zeroWriteCount;
    }
    if (m_setState == nullptr) {
        m_lastError[slotIndex] = kWin32ErrorSuccess;
        return;
    }
    const uint32_t err = m_setState(slotIndex, &vib);
    m_lastError[slotIndex] = err;
    if (err == kWin32ErrorDeviceNotConnected) {
        m_slotDisconnected[slotIndex] = true;
        m_disconnectedGeneration[slotIndex] = deviceGeneration;
        ++m_disconnectErrorCount;
    }
}

} // namespace nova::windows

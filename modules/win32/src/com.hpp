#pragma once

/// @file
/// Header-only COM RAII primitives shared across the Win32 backend.
/// Both `ComPtr` and `ComApartment` are inline so any translation unit can
/// hold COM interface pointers and manage apartment initialization without
/// pulling in the Win32 backend's heavier translation units.

#include <utility>

#include <objbase.h>
#include <unknwn.h>

namespace yucca::win32::detail
{

/// Strict-ownership smart pointer for COM interface pointers. Move-only,
/// calls `Release` in the destructor, and never copies so the reference
/// count cannot be accidentally double-released.
///
/// Ownership is acquired through two explicit factories so a raw COM
/// pointer never silently changes semantics at the call site:
///   * `adopt(p)`  -- take ownership of `p` without `AddRef` (typical
///     for COM out-params and `CoCreateInstance`).
///   * `add_ref(p)` -- borrow `p` and bump the refcount so this wrapper
///     owns its own reference.
template<typename Interface>
class ComPtr final
{
public:
    ComPtr() noexcept = default;

    ComPtr(const ComPtr&) = delete;
    ComPtr& operator=(const ComPtr&) = delete;

    ComPtr(ComPtr&& other) noexcept : m_pointer{other.detach()} {}

    ComPtr& operator=(ComPtr&& other) noexcept
    {
        if(this != &other)
        {
            reset(other.detach());
        }
        return *this;
    }

    ~ComPtr()
    {
        reset();
    }

    [[nodiscard]] static ComPtr adopt(Interface* pointer) noexcept
    {
        return ComPtr{pointer};
    }

    [[nodiscard]] static ComPtr add_ref(Interface* pointer) noexcept
    {
        if(pointer != nullptr)
        {
            pointer->AddRef();
        }
        return ComPtr{pointer};
    }

    [[nodiscard]] Interface* get() const noexcept
    {
        return m_pointer;
    }

    [[nodiscard]] Interface** put() noexcept
    {
        reset();
        return &m_pointer;
    }

    [[nodiscard]] void** put_void() noexcept
    {
        return reinterpret_cast<void**>(put());
    }

    [[nodiscard]] Interface* operator->() const noexcept
    {
        return m_pointer;
    }

    [[nodiscard]] explicit operator bool() const noexcept
    {
        return m_pointer != nullptr;
    }

    void reset(Interface* next = nullptr) noexcept
    {
        auto* old = std::exchange(m_pointer, next);
        if(old != nullptr)
        {
            old->Release();
        }
    }

    [[nodiscard]] Interface* detach() noexcept
    {
        return std::exchange(m_pointer, nullptr);
    }

private:
    explicit ComPtr(Interface* pointer) noexcept : m_pointer{pointer} {}

    Interface* m_pointer{};
};

/// RAII wrapper around `CoInitializeEx`. The win32 backend uses
/// `COINIT_APARTMENTTHREADED` because the immersive shell COM objects it
/// consumes are STA-bound. `RPC_E_CHANGED_MODE` is treated as available --
/// it means the thread is already an MTA (e.g., another library
/// initialized COM first) and our STA-only callers must accept that.
class ComApartment final
{
public:
    ComApartment() :
        m_result{[]
                 {
                     const HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
                     return hr == RPC_E_CHANGED_MODE ? S_OK : hr;
                 }()},
        m_uninitialize{m_result != RPC_E_CHANGED_MODE && SUCCEEDED(m_result)}
    {
    }

    ComApartment(const ComApartment&) = delete;
    ComApartment(ComApartment&&) = delete;
    ComApartment& operator=(const ComApartment&) = delete;
    ComApartment& operator=(ComApartment&&) = delete;

    ~ComApartment()
    {
        if(m_uninitialize)
        {
            CoUninitialize();
        }
    }

    [[nodiscard]] bool available() const noexcept
    {
        return SUCCEEDED(m_result);
    }

private:
    HRESULT m_result{E_FAIL};
    bool m_uninitialize{false};
};

} // namespace yucca::win32::detail

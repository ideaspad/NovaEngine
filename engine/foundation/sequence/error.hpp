#pragma once

#include <stddef.h>
#include <stdint.h>
#include <new>
#include <type_traits>
#include <utility>

#include "../text/string_view.hpp"

namespace nova {

// Fixed error codes (FR-002-01 / kernel.md). Values only identify the code;
// never iterate by numeric value. New entries are appended.
enum class ErrorCode : uint16_t {
    Ok = 0,
    InvalidArgument,
    NotFound,
    AlreadyExists,
    OutOfCapacity,
    CyclicDependency,
    MissingDependency,
    InvalidHandle,
    InvalidState,
    VersionMismatch,
    CompileFailed,
    IOError,
    UnsupportedPlatform,
    DeviceLost,
    SurfaceLost,
    InternalError,
    Canceled,
    QuotaExceeded,
    IncompatibleContent,
    OutOfMemory,
    SizeOverflow,
    InvalidAlignment,
    CrossContext,
    DuplicateKey,
    InvalidEncoding,
    Overflow,
    SingularMatrix,
    StaleLease,
    BufferTooSmall,
};

// Diagnostics borrow static text; constructing an Error never allocates.
struct Error {
    ErrorCode code = ErrorCode::Ok;
    StringView sourceTag{};
    StringView message{};
    uint32_t position = 0;

    [[nodiscard]] constexpr bool IsOk() const noexcept { return code == ErrorCode::Ok; }
};

template <typename T>
class Result {
public:
    Result(const T& value) noexcept(std::is_nothrow_copy_constructible_v<T>) : m_ok(true) {
        ConstructValue(value);
    }
    Result(T&& value) noexcept(std::is_nothrow_move_constructible_v<T>) : m_ok(true) {
        ConstructValue(std::move(value));
    }
    Result(const Error& error) noexcept : m_ok(false), m_error(error) {}
    Result(Error&& error) noexcept : m_ok(false), m_error(error) {}

    Result(const Result& other) noexcept(std::is_nothrow_copy_constructible_v<T>) : m_ok(other.m_ok), m_error(other.m_error) {
        if (m_ok) {
            ConstructValue(*other.TryValue());
        }
    }
    Result(Result&& other) noexcept(std::is_nothrow_move_constructible_v<T>) : m_ok(other.m_ok), m_error(other.m_error) {
        if (m_ok) {
            ConstructValue(std::move(*other.TryValue()));
            other.Reset();
        }
    }
    Result& operator=(const Result& other) {
        if (this != &other) {
            Reset();
            m_ok = other.m_ok;
            m_error = other.m_error;
            if (m_ok) {
                ConstructValue(*other.TryValue());
            }
        }
        return *this;
    }
    Result& operator=(Result&& other) {
        if (this != &other) {
            Reset();
            m_ok = other.m_ok;
            m_error = other.m_error;
            if (m_ok) {
                ConstructValue(std::move(*other.TryValue()));
                other.Reset();
            }
        }
        return *this;
    }
    ~Result() { Reset(); }

    [[nodiscard]] static Result Success(const T& value) noexcept(std::is_nothrow_copy_constructible_v<T>) {
        return Result(value);
    }
    [[nodiscard]] static Result Success(T&& value) noexcept(std::is_nothrow_move_constructible_v<T>) {
        return Result(std::move(value));
    }
    [[nodiscard]] static Result Failure(Error error) noexcept { return Result(error); }

    [[nodiscard]] bool IsOk() const noexcept { return m_ok; }
    [[nodiscard]] bool IsErr() const noexcept { return !m_ok; }
    [[nodiscard]] explicit operator bool() const noexcept { return m_ok; }

    [[nodiscard]] T* TryValue() noexcept {
        return m_ok ? reinterpret_cast<T*>(m_storage) : nullptr;
    }
    [[nodiscard]] const T* TryValue() const noexcept {
        return m_ok ? reinterpret_cast<const T*>(m_storage) : nullptr;
    }
    [[nodiscard]] T& Value() noexcept { return *reinterpret_cast<T*>(m_storage); }
    [[nodiscard]] const T& Value() const noexcept { return *reinterpret_cast<const T*>(m_storage); }
    [[nodiscard]] const Error& GetError() const noexcept { return m_error; }
    [[nodiscard]] ErrorCode Code() const noexcept { return m_ok ? ErrorCode::Ok : m_error.code; }

private:
    void ConstructValue(const T& value) {
        ::new (static_cast<void*>(m_storage)) T(value);
    }
    void ConstructValue(T&& value) {
        ::new (static_cast<void*>(m_storage)) T(std::move(value));
    }
    void Reset() noexcept {
        if (m_ok) {
            reinterpret_cast<T*>(m_storage)->~T();
            m_ok = false;
        }
    }

    bool m_ok = false;
    Error m_error{};
    alignas(T) unsigned char m_storage[sizeof(T)]{};
};

template <>
class Result<void> {
public:
    Result() noexcept = default;
    Result(const Error& error) noexcept : m_ok(error.code == ErrorCode::Ok), m_error(error) {}

    [[nodiscard]] static Result Success() noexcept { return Result(); }
    [[nodiscard]] static Result Failure(Error error) noexcept {
        Result result;
        result.m_ok = false;
        result.m_error = error;
        return result;
    }

    [[nodiscard]] bool IsOk() const noexcept { return m_ok; }
    [[nodiscard]] bool IsErr() const noexcept { return !m_ok; }
    [[nodiscard]] explicit operator bool() const noexcept { return m_ok; }
    [[nodiscard]] const Error& GetError() const noexcept { return m_error; }
    [[nodiscard]] ErrorCode Code() const noexcept { return m_ok ? ErrorCode::Ok : m_error.code; }

private:
    bool m_ok = true;
    Error m_error{};
};

} // namespace nova

#pragma once

#include <assert.h>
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
    static constexpr bool kNothrowTransfer = std::is_move_constructible_v<T>
                                                 ? std::is_nothrow_move_constructible_v<T>
                                                 : std::is_nothrow_copy_constructible_v<T>;

public:
    Result(const T& value) noexcept(std::is_nothrow_copy_constructible_v<T>)
        requires std::is_copy_constructible_v<T>
        : m_storage(), m_ok(true) {
        ConstructValue(value);
    }
    Result(T&& value) noexcept(kNothrowTransfer)
        requires(std::is_move_constructible_v<T> || std::is_copy_constructible_v<T>)
        : m_storage(), m_ok(true) {
        ConstructFromStaged(value);
    }
    Result(const Error& error) noexcept : m_storage(error), m_ok(false) {}
    Result(Error&& error) noexcept : m_storage(std::move(error)), m_ok(false) {}

    Result(const Result& other) noexcept(std::is_nothrow_copy_constructible_v<T>)
        requires std::is_copy_constructible_v<T>
        : m_storage(), m_ok(other.m_ok) {
        if (m_ok) {
            ConstructValue(*other.TryValue());
        } else {
            ConstructError(other.m_storage.error);
        }
    }
    Result(Result&& other) noexcept(kNothrowTransfer)
        requires(std::is_move_constructible_v<T> || std::is_copy_constructible_v<T>)
        : m_storage(), m_ok(other.m_ok) {
        if (m_ok) {
            ConstructFromStaged(*other.TryValue());
            other.ResetToError(Error{});
        } else {
            ConstructError(std::move(other.m_storage.error));
        }
    }
    Result& operator=(const Result& other) noexcept(std::is_nothrow_copy_constructible_v<T> && kNothrowTransfer)
        requires std::is_copy_constructible_v<T>
    {
        if (this != &other) {
            if (other.m_ok) {
                // Stage from source before destroying *this to prevent self-nested assignment UAF.
                T copy(*other.TryValue());
                DestroyActive();
                ConstructFromStaged(copy);
                m_ok = true;
            } else {
                const Error error = other.m_storage.error;
                DestroyActive();
                ConstructError(error);
                m_ok = false;
            }
        }
        return *this;
    }
    Result& operator=(Result&& other) noexcept(kNothrowTransfer)
        requires(std::is_move_constructible_v<T> || std::is_copy_constructible_v<T>)
    {
        if (this != &other) {
            if (other.m_ok) {
                // Move/copy and reset source before destroying *this so a nested other is still alive.
                if constexpr (std::is_move_constructible_v<T>) {
                    T moved(std::move(*other.TryValue()));
                    other.ResetToError(Error{});
                    DestroyActive();
                    ConstructValue(std::move(moved));
                } else {
                    T copy(static_cast<const T&>(*other.TryValue()));
                    other.ResetToError(Error{});
                    DestroyActive();
                    ConstructValue(copy);
                }
                m_ok = true;
            } else {
                const Error error = std::move(other.m_storage.error);
                DestroyActive();
                ConstructError(error);
                m_ok = false;
            }
        }
        return *this;
    }
    ~Result() { DestroyActive(); }

    [[nodiscard]] static Result Success(const T& value) noexcept(std::is_nothrow_copy_constructible_v<T>) {
        return Result(value);
    }
    [[nodiscard]] static Result Success(T&& value) noexcept(kNothrowTransfer) {
        if constexpr (std::is_move_constructible_v<T>) {
            return Result(std::move(value));
        } else {
            return Result(static_cast<const T&>(value));
        }
    }
    [[nodiscard]] static Result Failure(Error error) noexcept { return Result(std::move(error)); }

    [[nodiscard]] bool IsOk() const noexcept { return m_ok; }
    [[nodiscard]] bool IsErr() const noexcept { return !m_ok; }
    [[nodiscard]] explicit operator bool() const noexcept { return m_ok; }

    [[nodiscard]] T* TryValue() noexcept {
        return m_ok ? std::launder(__builtin_addressof(m_storage.value)) : nullptr;
    }
    [[nodiscard]] const T* TryValue() const noexcept {
        return m_ok ? std::launder(__builtin_addressof(m_storage.value)) : nullptr;
    }
    [[nodiscard]] T& Value() noexcept {
        assert(m_ok && "Result::Value() called when Result holds an Error");
        return *std::launder(__builtin_addressof(m_storage.value));
    }
    [[nodiscard]] const T& Value() const noexcept {
        assert(m_ok && "Result::Value() called when Result holds an Error");
        return *std::launder(__builtin_addressof(m_storage.value));
    }
    [[nodiscard]] const Error& GetError() const noexcept {
        static constexpr Error kOkError{};
        return m_ok ? kOkError : m_storage.error;
    }
    [[nodiscard]] ErrorCode Code() const noexcept { return m_ok ? ErrorCode::Ok : m_storage.error.code; }

private:
    union Storage {
        unsigned char uninit;
        Error error;
        T value;

        Storage() noexcept : uninit(0) {}
        explicit Storage(const Error& err) noexcept : error(err) {}
        explicit Storage(Error&& err) noexcept : error(std::move(err)) {}
        ~Storage() noexcept {}
    };

    void ConstructValue(const T& value) noexcept(std::is_nothrow_copy_constructible_v<T>) {
        ::new (static_cast<void*>(__builtin_addressof(m_storage.value))) T(value);
    }
    void ConstructValue(T&& value) noexcept(std::is_nothrow_move_constructible_v<T>) {
        ::new (static_cast<void*>(__builtin_addressof(m_storage.value))) T(std::move(value));
    }
    void ConstructFromStaged(T& staged) noexcept(kNothrowTransfer) {
        if constexpr (std::is_move_constructible_v<T>) {
            ConstructValue(std::move(staged));
        } else {
            ConstructValue(static_cast<const T&>(staged));
        }
    }
    void ConstructError(const Error& error) noexcept {
        ::new (static_cast<void*>(&m_storage.error)) Error(error);
    }
    void ConstructError(Error&& error) noexcept {
        ::new (static_cast<void*>(&m_storage.error)) Error(std::move(error));
    }
    void DestroyActive() noexcept {
        if (m_ok) {
            std::launder(__builtin_addressof(m_storage.value))->~T();
        } else {
            m_storage.error.~Error();
        }
    }
    void ResetToError(Error error) noexcept {
        DestroyActive();
        ConstructError(std::move(error));
        m_ok = false;
    }

    Storage m_storage;
    bool m_ok = false;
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

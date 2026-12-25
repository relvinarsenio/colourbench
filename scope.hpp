/**
 * @file scope.hpp
 * @brief Scope guards and unique resource ownership utilities.
 * @note Requires C++23 or later.
 *
 * Copyright (c) 2025-2026 Alfie Ardinata
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 *
 * SPDX-License-Identifier: MPL-2.0
 */

#pragma once

#if defined(_MSVC_LANG)
#if _MSVC_LANG <= 202002L
#error "scope.hpp requires C++23 or later"
#endif
#elif __cplusplus <= 202002L
#error "scope.hpp requires C++23 or later"
#endif
#define STX_LIB_VERSION 202612L

#include <concepts>
#include <exception>
#include <functional>
#include <optional>
#include <type_traits>
#include <utility>

#if !defined(__cpp_lib_reference_from_temporary) || __cpp_lib_reference_from_temporary < 202202L
#error "scope.hpp requires std::reference_constructs_from_temporary"
#endif

namespace stx {
namespace detail {

template <typename R> using resource_argument_t = std::conditional_t<std::is_reference_v<R>, R, R&>;

template <typename EF>
concept scope_exit_object = std::is_object_v<EF> && std::destructible<EF>;

template <typename EF>
concept scope_exit_reference = std::is_lvalue_reference_v<EF>
    && (std::is_object_v<std::remove_reference_t<EF>> || std::is_function_v<std::remove_reference_t<EF>>);

template <typename EF>
concept scope_exit_function
    = !std::is_rvalue_reference_v<EF> && std::invocable<EF&> && (scope_exit_object<EF> || scope_exit_reference<EF>);

template <typename T>
concept nothrow_movable_or_copyable = std::is_nothrow_move_constructible_v<T> || std::is_copy_constructible_v<T>;

template <typename T, typename U>
concept non_narrowing_resource_constructible
    = std::is_constructible_v<T, U> && (!std::is_scalar_v<T> || requires(U&& value) { T { std::forward<U>(value) }; });

template <typename EF, typename EFP>
concept scope_function_argument = std::constructible_from<EF, EFP> && std::invocable<EFP&>
    && (!std::is_reference_v<EF>
        || (std::is_lvalue_reference_v<EFP> && !std::reference_constructs_from_temporary_v<EF, EFP>))
    && (std::is_reference_v<EF> || std::is_nothrow_constructible_v<EF, EFP> || std::is_constructible_v<EF, EFP&>);

template <typename EF, typename EFP>
[[nodiscard]] constexpr decltype(auto) scope_function_source(EFP& function) noexcept(
    !std::is_reference_v<EF> || std::is_nothrow_constructible_v<EF, EFP&>) {
    if constexpr (std::is_reference_v<EF>) {
        return static_cast<EF>(function);
    } else if constexpr (!std::is_lvalue_reference_v<EFP> && std::is_nothrow_constructible_v<EF, EFP>) {
        return static_cast<EFP&&>(function);
    } else {
        return static_cast<std::remove_reference_t<EFP>&>(function);
    }
}

template <typename EF, bool TrackExceptions, bool CallOnConstructionFailure = true> class scope_guard_storage;

template <typename F, bool CallOnConstructionFailure> class construction_rollback {
    template <typename, bool, bool> friend class scope_guard_storage;

    F& function_;
    bool active_ { true };

    constexpr explicit construction_rollback(F& function) noexcept
        : function_(function) {}

    constexpr ~construction_rollback() noexcept {
        if constexpr (CallOnConstructionFailure) {
            if (active_) { function_(); }
        }
    }

    constexpr void dismiss() noexcept { active_ = false; }

public:
    construction_rollback(const construction_rollback&)            = delete;
    construction_rollback& operator=(const construction_rollback&) = delete;
};

template <typename EF> class scope_guard_storage<EF, false, true> {
protected:
    [[no_unique_address]] EF exit_function_;
    bool execute_on_destruction_ { true };

    [[nodiscard]] static constexpr decltype(auto) select_move_source(scope_guard_storage& rhs) noexcept {
        if constexpr (std::is_reference_v<EF>) {
            return (rhs.exit_function_);
        } else {
            return std::move_if_noexcept(rhs.exit_function_);
        }
    }

private:
    template <typename EFP>
    constexpr scope_guard_storage(EFP&& function,
        construction_rollback<std::remove_reference_t<EFP>, true>&&
            rollback) noexcept(std::is_nothrow_constructible_v<EF, EFP> || std::is_nothrow_constructible_v<EF, EFP&>)
        : exit_function_(scope_function_source<EF, EFP>(function)) {
        rollback.dismiss();
    }

public:
    template <typename EFP>
        requires scope_function_argument<EF, EFP>
    constexpr explicit scope_guard_storage(EFP&& function) noexcept(
        std::is_nothrow_constructible_v<EF, EFP> || std::is_nothrow_constructible_v<EF, EFP&>)
        : scope_guard_storage(
              std::forward<EFP>(function), construction_rollback<std::remove_reference_t<EFP>, true> { function }) {}

    constexpr scope_guard_storage(scope_guard_storage&& rhs) noexcept(
        std::is_nothrow_move_constructible_v<EF> || std::is_nothrow_copy_constructible_v<EF>)
        requires nothrow_movable_or_copyable<EF>
        : exit_function_(select_move_source(rhs))
        , execute_on_destruction_(std::exchange(rhs.execute_on_destruction_, false)) {}

    scope_guard_storage(const scope_guard_storage&)            = delete;
    scope_guard_storage& operator=(const scope_guard_storage&) = delete;
    scope_guard_storage& operator=(scope_guard_storage&&)      = delete;

    constexpr void release() noexcept { execute_on_destruction_ = false; }

    [[nodiscard]] constexpr bool execute_on_destruction() const noexcept { return execute_on_destruction_; }

    [[nodiscard]] constexpr decltype(auto) exit_function() noexcept { return (exit_function_); }
};

template <typename EF, bool CallOnConstructionFailure> class scope_guard_storage<EF, true, CallOnConstructionFailure> {
protected:
    [[no_unique_address]] EF exit_function_;
    bool execute_on_destruction_ { true };
    int uncaught_on_creation_ { std::uncaught_exceptions() };

    [[nodiscard]] static constexpr decltype(auto) select_move_source(scope_guard_storage& rhs) noexcept {
        if constexpr (std::is_reference_v<EF>) {
            return (rhs.exit_function_);
        } else {
            return std::move_if_noexcept(rhs.exit_function_);
        }
    }

private:
    template <typename EFP>
    scope_guard_storage(EFP&& function,
        construction_rollback<std::remove_reference_t<EFP>, CallOnConstructionFailure>&&
            rollback) noexcept(std::is_nothrow_constructible_v<EF, EFP> || std::is_nothrow_constructible_v<EF, EFP&>)
        : exit_function_(scope_function_source<EF, EFP>(function)) {
        rollback.dismiss();
    }

public:
    template <typename EFP>
        requires scope_function_argument<EF, EFP>
    explicit scope_guard_storage(EFP&& function) noexcept(
        std::is_nothrow_constructible_v<EF, EFP> || std::is_nothrow_constructible_v<EF, EFP&>)
        : scope_guard_storage(std::forward<EFP>(function),
              construction_rollback<std::remove_reference_t<EFP>, CallOnConstructionFailure> { function }) {}

    scope_guard_storage(scope_guard_storage&& rhs) noexcept(
        std::is_nothrow_move_constructible_v<EF> || std::is_nothrow_copy_constructible_v<EF>)
        requires nothrow_movable_or_copyable<EF>
        : exit_function_(select_move_source(rhs))
        , execute_on_destruction_(rhs.execute_on_destruction_)
        , uncaught_on_creation_(rhs.uncaught_on_creation_) {
        rhs.release();
    }

    scope_guard_storage(const scope_guard_storage&)            = delete;
    scope_guard_storage& operator=(const scope_guard_storage&) = delete;
    scope_guard_storage& operator=(scope_guard_storage&&)      = delete;

    constexpr void release() noexcept { execute_on_destruction_ = false; }

    [[nodiscard]] constexpr bool execute_on_destruction() const noexcept { return execute_on_destruction_; }

    [[nodiscard]] constexpr int uncaught_on_creation() const noexcept { return uncaught_on_creation_; }

    [[nodiscard]] constexpr decltype(auto) exit_function() noexcept { return (exit_function_); }
};

/**
 * @brief Keeps a constructed resource alive until its deleter is available.
 * @details The optional deleter allows constructor failure to clean up the resource.
 */
template <typename R, typename D> class unique_resource_storage {
public:
    using resource_storage_type
        = std::conditional_t<std::is_reference_v<R>, std::reference_wrapper<std::remove_reference_t<R>>, R>;

private:
    resource_storage_type resource_;
    std::optional<D> deleter_;
    bool execute_on_reset_ { false };

    template <typename RR, typename DD>
    [[nodiscard]] static constexpr resource_storage_type construct_resource(
        RR&& resource, [[maybe_unused]] DD& deleter, [[maybe_unused]] bool execute_on_reset)
#if defined(__cpp_exceptions) || defined(_CPPUNWIND)
        try
#endif
    {
        if constexpr (std::is_scalar_v<resource_storage_type>
            && !std::is_nothrow_constructible_v<resource_storage_type, RR>) {
            return resource_storage_type { resource };
        } else if constexpr (std::is_scalar_v<resource_storage_type>) {
            return resource_storage_type { std::forward<RR>(resource) };
        } else if constexpr (std::is_nothrow_constructible_v<resource_storage_type, RR>) {
            return resource_storage_type(std::forward<RR>(resource));
        } else {
            return resource_storage_type(resource);
        }
    }
#if defined(__cpp_exceptions) || defined(_CPPUNWIND)
    catch (...) {
        if (execute_on_reset) { deleter(resource); }
        throw;
    }
#endif

    [[nodiscard]] constexpr decltype(auto) resource_argument() noexcept {
        if constexpr (std::is_reference_v<R>) {
            return resource_.get();
        } else {
            return (resource_);
        }
    }

    [[nodiscard]] constexpr decltype(auto) resource_argument() const noexcept {
        if constexpr (std::is_reference_v<R>) {
            return resource_.get();
        } else {
            return (resource_);
        }
    }

    template <typename DD> constexpr void construct_deleter(DD&& deleter) {
        if constexpr (std::is_nothrow_constructible_v<D, DD>) {
            deleter_.emplace(std::forward<DD>(deleter));
        } else {
            deleter_.emplace(deleter);
        }
    }

    constexpr void construct_deleter_from(unique_resource_storage& rhs) {
        deleter_.emplace(std::move_if_noexcept(*rhs.deleter_));
    }

    [[nodiscard]] static constexpr resource_storage_type move_or_copy_resource(resource_storage_type& resource) {
        return std::move_if_noexcept(resource);
    }

public:
    constexpr unique_resource_storage()
        requires(std::is_default_constructible_v<resource_storage_type> && std::is_default_constructible_v<D>)
        : resource_ {}
        , deleter_ { std::in_place }
        , execute_on_reset_ { false } {}

    template <typename RR, typename DD>
        requires non_narrowing_resource_constructible<resource_storage_type, RR> && std::is_constructible_v<D, DD>
                     && (std::is_nothrow_constructible_v<resource_storage_type, RR>
                         || non_narrowing_resource_constructible<resource_storage_type, RR&>)
                     && (std::is_nothrow_constructible_v<D, DD> || std::is_constructible_v<D, DD&>)
    constexpr unique_resource_storage(RR&& resource, DD&& deleter, bool execute_on_reset) noexcept(
        (std::is_nothrow_constructible_v<resource_storage_type, RR>
            || std::is_nothrow_constructible_v<resource_storage_type, RR&>)
        && (std::is_nothrow_constructible_v<D, DD> || std::is_nothrow_constructible_v<D, DD&>))
        : resource_(construct_resource(std::forward<RR>(resource), deleter, execute_on_reset))
        , deleter_ {}
        , execute_on_reset_ { execute_on_reset } {
        static_assert(
            requires(DD& d, RR& r, resource_argument_t<R> stored_resource, D& stored_deleter) {
                d(r);
                d(stored_resource);
                stored_deleter(stored_resource);
            }, "The supplied and stored deleters must accept the relevant resources");
#if defined(__cpp_exceptions) || defined(_CPPUNWIND)
        if constexpr (std::is_nothrow_constructible_v<resource_storage_type, RR>
            || std::is_nothrow_constructible_v<resource_storage_type, RR&>) {
            if constexpr (std::is_nothrow_constructible_v<D, DD> || std::is_nothrow_constructible_v<D, DD&>) {
                construct_deleter(std::forward<DD>(deleter));
            } else {
                try {
                    construct_deleter(std::forward<DD>(deleter));
                } catch (...) {
                    if (execute_on_reset_) { deleter(resource_argument()); }
                    throw;
                }
            }
        } else {
            try {
                construct_deleter(std::forward<DD>(deleter));
            } catch (...) {
                if (execute_on_reset_) { deleter(resource_argument()); }
                throw;
            }
        }
#else
        construct_deleter(std::forward<DD>(deleter));
#endif
    }

    constexpr unique_resource_storage(unique_resource_storage&& rhs) noexcept(
        std::is_nothrow_move_constructible_v<resource_storage_type> && std::is_nothrow_move_constructible_v<D>)
        requires nothrow_movable_or_copyable<resource_storage_type> && nothrow_movable_or_copyable<D>
        : resource_(move_or_copy_resource(rhs.resource_))
        , deleter_ {}
        , execute_on_reset_ { false } {
#if defined(__cpp_exceptions) || defined(_CPPUNWIND)
        if constexpr (std::is_nothrow_move_constructible_v<D>) {
            construct_deleter_from(rhs);
        } else {
            try {
                construct_deleter_from(rhs);
            } catch (...) {
                if constexpr (std::is_nothrow_move_constructible_v<resource_storage_type>) {
                    if (rhs.execute_on_reset_) {
                        (*rhs.deleter_)(resource_argument());
                        rhs.execute_on_reset_ = false;
                    }
                }
                throw;
            }
        }
#else
        construct_deleter_from(rhs);
#endif
        execute_on_reset_ = std::exchange(rhs.execute_on_reset_, false);
    }

    unique_resource_storage(const unique_resource_storage&)            = delete;
    unique_resource_storage& operator=(const unique_resource_storage&) = delete;

    constexpr unique_resource_storage& operator=(unique_resource_storage&& rhs) noexcept(
        std::is_nothrow_move_assignable_v<resource_storage_type> && std::is_nothrow_move_assignable_v<D>)
        requires(std::is_nothrow_move_assignable_v<resource_storage_type>
                    || std::is_copy_assignable_v<resource_storage_type>)
        && (std::is_nothrow_move_assignable_v<D> || std::is_copy_assignable_v<D>)
    {
        reset();

        if constexpr (std::is_nothrow_move_assignable_v<resource_storage_type>
            && std::is_nothrow_move_assignable_v<D>) {
            resource_ = std::move(rhs.resource_);
            *deleter_ = std::move(*rhs.deleter_);
        } else if constexpr (std::is_nothrow_move_assignable_v<resource_storage_type>) {
            *deleter_ = std::as_const(*rhs.deleter_);
            resource_ = std::move(rhs.resource_);
        } else if constexpr (std::is_nothrow_move_assignable_v<D>) {
            resource_ = std::as_const(rhs.resource_);
            *deleter_ = std::move(*rhs.deleter_);
        } else {
            resource_ = std::as_const(rhs.resource_);
            *deleter_ = std::as_const(*rhs.deleter_);
        }

        execute_on_reset_ = std::exchange(rhs.execute_on_reset_, false);
        return *this;
    }

    constexpr void reset() noexcept {
        if (execute_on_reset_) {
            execute_on_reset_ = false;
            (*deleter_)(resource_argument());
        }
    }

    template <typename RR>
        requires(!std::reference_constructs_from_temporary_v<R, RR>
            && (std::is_nothrow_assignable_v<resource_storage_type&, RR>
                || std::is_assignable_v<resource_storage_type&, const std::remove_reference_t<RR>&>))
    constexpr void reset(RR&& resource) {
        static_assert(
            requires(D& deleter, RR& incoming_resource) { deleter(incoming_resource); },
            "The deleter must accept the replacement resource");
        reset();

        if constexpr (std::is_nothrow_assignable_v<resource_storage_type&, RR>) {
            resource_ = std::forward<RR>(resource);
        } else {
#if defined(__cpp_exceptions) || defined(_CPPUNWIND)
            try {
                resource_ = std::as_const(resource);
            } catch (...) {
                (*deleter_)(resource);
                throw;
            }
#else
            resource_ = std::as_const(resource);
#endif
        }

        execute_on_reset_ = true;
    }

    constexpr void release() noexcept { execute_on_reset_ = false; }

    [[nodiscard]] constexpr const R& get() const noexcept {
        if constexpr (std::is_reference_v<R>) {
            return resource_.get();
        } else {
            return resource_;
        }
    }

    [[nodiscard]] constexpr const D& get_deleter() const noexcept { return *deleter_; }
};

template <typename T>
concept unique_resource_value = std::is_object_v<T> && std::destructible<T>
    && (std::copy_constructible<T> || (std::move_constructible<T> && std::is_nothrow_move_constructible_v<T>));

template <typename R>
concept unique_resource_resource
    = (std::is_object_v<R> || std::is_lvalue_reference_v<R>) && unique_resource_value<std::remove_reference_t<R>>;

template <typename R, typename D>
concept unique_resource_types = unique_resource_resource<R> && unique_resource_value<D>
    && requires(D& deleter, resource_argument_t<R> resource) { deleter(resource); };

template <typename R, typename S>
concept comparable_with_invalid = requires(R&& r, const S& s) {
    { (r == s) ? true : false } -> std::same_as<bool>;
};

} // namespace detail

template <typename EF>
    requires detail::scope_exit_function<EF>
class [[nodiscard]] scope_exit : private detail::scope_guard_storage<EF, false> {
    using base = detail::scope_guard_storage<EF, false>;

public:
    template <typename EFP>
        requires(!std::same_as<std::remove_cvref_t<EFP>, scope_exit>) && detail::scope_function_argument<EF, EFP>
    constexpr explicit scope_exit(EFP&& function) noexcept(
        std::is_nothrow_constructible_v<EF, EFP> || std::is_nothrow_constructible_v<EF, EFP&>)
        : base(std::forward<EFP>(function)) {}

    scope_exit(scope_exit&&)
        requires detail::nothrow_movable_or_copyable<EF>
    = default;

    constexpr ~scope_exit() noexcept {
        if (this->execute_on_destruction()) { this->exit_function()(); }
    }

    using base::release;
};

template <typename EF>
    requires detail::scope_exit_function<EF>
class [[nodiscard]] scope_fail : private detail::scope_guard_storage<EF, true, true> {
    using base = detail::scope_guard_storage<EF, true, true>;

public:
    template <typename EFP>
        requires(!std::same_as<std::remove_cvref_t<EFP>, scope_fail>) && detail::scope_function_argument<EF, EFP>
    explicit scope_fail(EFP&& function) noexcept(
        std::is_nothrow_constructible_v<EF, EFP> || std::is_nothrow_constructible_v<EF, EFP&>)
        : base(std::forward<EFP>(function)) {}

    scope_fail(scope_fail&&)
        requires detail::nothrow_movable_or_copyable<EF>
    = default;

    ~scope_fail() noexcept {
        if (this->execute_on_destruction() && std::uncaught_exceptions() > this->uncaught_on_creation()) {
            this->exit_function()();
        }
    }

    using base::release;
};

template <typename EF>
    requires detail::scope_exit_function<EF>
class [[nodiscard]] scope_success : private detail::scope_guard_storage<EF, true, false> {
    using base = detail::scope_guard_storage<EF, true, false>;

public:
    template <typename EFP>
        requires(!std::same_as<std::remove_cvref_t<EFP>, scope_success>) && detail::scope_function_argument<EF, EFP>
    explicit scope_success(EFP&& function) noexcept(
        std::is_nothrow_constructible_v<EF, EFP> || std::is_nothrow_constructible_v<EF, EFP&>)
        : base(std::forward<EFP>(function)) {}

    scope_success(scope_success&&)
        requires detail::nothrow_movable_or_copyable<EF>
    = default;

    ~scope_success() noexcept(noexcept(std::declval<EF&>()())) {
        if (this->execute_on_destruction() && std::uncaught_exceptions() <= this->uncaught_on_creation()) {
            this->exit_function()();
        }
    }

    using base::release;
};

template <typename EF> scope_exit(EF) -> scope_exit<EF>;

template <typename EF> scope_fail(EF) -> scope_fail<EF>;

template <typename EF> scope_success(EF) -> scope_success<EF>;

template <typename R, typename D>
    requires detail::unique_resource_types<R, D>
class [[nodiscard]] unique_resource {
    using storage_type          = detail::unique_resource_storage<R, D>;
    using resource_storage_type = typename storage_type::resource_storage_type;

    storage_type storage_;

    struct factory_tag {};

    template <typename RR, typename DD>
        requires detail::non_narrowing_resource_constructible<resource_storage_type, RR>
        && std::is_constructible_v<D, DD>
        && (std::is_nothrow_constructible_v<resource_storage_type, RR>
            || detail::non_narrowing_resource_constructible<resource_storage_type, RR&>)
        && (std::is_nothrow_constructible_v<D, DD> || std::is_constructible_v<D, DD&>)
    constexpr unique_resource(factory_tag, RR&& resource, DD&& deleter, bool execute_on_reset) noexcept(
        (std::is_nothrow_constructible_v<resource_storage_type, RR>
            || std::is_nothrow_constructible_v<resource_storage_type, RR&>)
        && (std::is_nothrow_constructible_v<D, DD> || std::is_nothrow_constructible_v<D, DD&>))
        : storage_(std::forward<RR>(resource), std::forward<DD>(deleter), execute_on_reset) {}

    template <typename RR, typename DD, typename S>
        requires detail::comparable_with_invalid<RR, S>
    friend constexpr unique_resource<std::decay_t<RR>, std::decay_t<DD>> make_unique_resource_checked(
        RR&&, const S&, DD&&) noexcept(std::is_nothrow_constructible_v<std::decay_t<RR>, RR>
        && std::is_nothrow_constructible_v<std::decay_t<DD>, DD>);

public:
    constexpr unique_resource()
        requires(std::is_default_constructible_v<R> && std::is_default_constructible_v<D>)
    = default;

    template <typename RR, typename DD>
        requires detail::non_narrowing_resource_constructible<resource_storage_type, RR>
        && std::is_constructible_v<D, DD>
        && (std::is_nothrow_constructible_v<resource_storage_type, RR>
            || detail::non_narrowing_resource_constructible<resource_storage_type, RR&>)
        && (std::is_nothrow_constructible_v<D, DD> || std::is_constructible_v<D, DD&>)
    constexpr unique_resource(RR&& resource, DD&& deleter) noexcept(
        (std::is_nothrow_constructible_v<resource_storage_type, RR>
            || std::is_nothrow_constructible_v<resource_storage_type, RR&>)
        && (std::is_nothrow_constructible_v<D, DD> || std::is_nothrow_constructible_v<D, DD&>))
        : storage_(std::forward<RR>(resource), std::forward<DD>(deleter), true) {}

    unique_resource(unique_resource&&)
        requires detail::nothrow_movable_or_copyable<resource_storage_type> && detail::nothrow_movable_or_copyable<D>
    = default;

    constexpr ~unique_resource() noexcept { storage_.reset(); }

    unique_resource(const unique_resource&)            = delete;
    unique_resource& operator=(const unique_resource&) = delete;

    constexpr unique_resource& operator=(unique_resource&& rhs) noexcept(
        std::is_nothrow_move_assignable_v<resource_storage_type> && std::is_nothrow_move_assignable_v<D>)
        requires(std::is_nothrow_move_assignable_v<resource_storage_type>
                    || std::is_copy_assignable_v<resource_storage_type>)
        && (std::is_nothrow_move_assignable_v<D> || std::is_copy_assignable_v<D>)
    {
        if (this == &rhs) { return *this; }

        storage_ = std::move(rhs.storage_);
        return *this;
    }

    constexpr void reset() noexcept { storage_.reset(); }

    template <typename RR>
        requires(!std::reference_constructs_from_temporary_v<R, RR>
            && (std::is_nothrow_assignable_v<resource_storage_type&, RR>
                || std::is_assignable_v<resource_storage_type&, const std::remove_reference_t<RR>&>))
    constexpr void reset(RR&& resource) {
        storage_.reset(std::forward<RR>(resource));
    }

    constexpr void release() noexcept { storage_.release(); }

    [[nodiscard]] constexpr const R& get() const noexcept { return storage_.get(); }

    [[nodiscard]] constexpr const D& get_deleter() const noexcept { return storage_.get_deleter(); }

    [[nodiscard]] constexpr auto operator*() const noexcept -> std::add_lvalue_reference_t<std::remove_pointer_t<R>>
        requires(std::is_pointer_v<R> && !std::is_void_v<std::remove_pointer_t<R>>)
    {
        return *get();
    }

    [[nodiscard]] constexpr R operator->() const noexcept
        requires std::is_pointer_v<R>
    {
        return get();
    }
};

template <typename R, typename D> unique_resource(R, D) -> unique_resource<R, D>;

template <typename R, typename D, typename S = std::decay_t<R>>
    requires detail::comparable_with_invalid<R, S>
[[nodiscard]] constexpr unique_resource<std::decay_t<R>, std::decay_t<D>> make_unique_resource_checked(
    R&& resource, const S& invalid, D&& deleter) noexcept(std::is_nothrow_constructible_v<std::decay_t<R>, R>
    && std::is_nothrow_constructible_v<std::decay_t<D>, D>) {
    const bool is_valid = !((resource == invalid) ? true : false);

    using result_type = unique_resource<std::decay_t<R>, std::decay_t<D>>;

    return result_type(
        typename result_type::factory_tag {}, std::forward<R>(resource), std::forward<D>(deleter), is_valid);
}

} // namespace stx

#pragma once

#include <expected>
#include <format>
#include <string>
#include <utility>

namespace slop {

struct Error {
    std::string message;
};

template <class T>
using Result = std::expected<T, Error>;

using Status = std::expected<void, Error>;

template <class... Args>
[[nodiscard]] std::unexpected<Error> fail(std::format_string<Args...> fmt, Args&&... args) {
    return std::unexpected(Error{std::format(fmt, std::forward<Args>(args)...)});
}

}  // namespace slop

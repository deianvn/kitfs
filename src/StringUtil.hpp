#pragma once

#include <algorithm>
#include <cctype>
#include <string>
#include <string_view>

namespace kitfs::detail {

    inline std::string toLowerCopy(std::string_view sv) {
        std::string out(sv);
        std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
        return out;
    }

} // namespace kitfs::detail

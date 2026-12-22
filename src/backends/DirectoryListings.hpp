#pragma once

#include "kitfs/Types.hpp"
#include "kitfs/Uri.hpp"

namespace kitfs::detail {

    std::vector<Entry> parseFtpListing(const Uri& directory, const std::string& raw, bool isMlsd);
    std::vector<Entry> parseWebDavListing(const Uri& target, const std::string& responseBody, int depth);

} // namespace kitfs::detail

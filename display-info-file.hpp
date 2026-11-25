// Copyright (c) 2026 acrion innovations GmbH
// Authors: Stefan Zipproth, s.zipproth@acrion.ch
//
// This file is part of wayland-display-info, see https://github.com/acrion/wayland-display-info
//
// wayland-display-info is free software: you can redistribute it and/or modify
// it under the terms of the GNU Affero General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
//
// wayland-display-info is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
// GNU Affero General Public License for more details.
//
// You should have received a copy of the GNU Affero General Public License
// along with wayland-display-info. If not, see <https://www.gnu.org/licenses/>.

#pragma once

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <system_error>
#include <utility>

// display-info, replaced solely when the content it holds undergoes a change.
//
// The compositor completes every change to its outputs with a `done` event,
// even when display-info remains unchanged. A monitor in standby that
// disconnects and reconnects every few seconds causes such an event each time,
// and every replacement of the file makes each consumer process it again.
class DisplayInfoFile {
public:
    DisplayInfoFile(std::filesystem::path path, std::filesystem::path tmp_path)
        : path_(std::move(path)), tmp_path_(std::move(tmp_path)) {}

    // Writes `content` to the temporary file and then renames it to
    // display-info, unless `content` matches the data this object last wrote.
    // The first invocation writes in any case, even if the file, left over from
    // a prior execution, already contains identical content. A write operation
    // that fails, whether during opening or at a later stage, leaves
    // display-info unchanged and is not remembered, ensuring the next call
    // tries again.
    void update(const std::string &content) {
        if (last_written_ == content) return;

        {
            std::ofstream f(tmp_path_, std::ios::trunc);
            if (!f) { std::perror("tmp"); return; }
            f << content;
            // close() writes any data remaining in the buffer, hence a full
            // disk or an exhausted quota only becomes apparent in the stream's
            // state afterwards.
            f.close();
            if (!f) { std::perror("tmp"); return; }
        }

        std::error_code ec;
        std::filesystem::rename(tmp_path_, path_, ec);
        if (ec) { std::perror("rename"); return; }

        last_written_ = content;
    }

private:
    std::filesystem::path path_;
    std::filesystem::path tmp_path_;

    // Unset until a write operation succeeds. An empty string is considered
    // regular content: it signifies no output is enabled.
    std::optional<std::string> last_written_;
};

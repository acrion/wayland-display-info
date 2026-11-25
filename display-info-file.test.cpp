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

#include <doctest/doctest.h>

#include "display-info-file.hpp"

#include <chrono>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>

#include <sys/resource.h>

namespace fs = std::filesystem;

namespace {

// A separate directory for a single test, deleted once the test ends.
struct ScratchDir {
    fs::path path;

    ScratchDir() {
        std::string pattern = (fs::temp_directory_path() / "display-info-file-test.XXXXXX").string();
        const bool created  = mkdtemp(pattern.data()) != nullptr;
        REQUIRE(created);
        path = pattern;
    }

    ~ScratchDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

std::string read_file(const fs::path &path) {
    std::ifstream f(path);
    return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}

// Sets the file's modification time to one day back and returns the value as
// stored. A subsequent file that replaces it will possess a distinct
// timestamp.
fs::file_time_type backdate(const fs::path &path) {
    fs::last_write_time(path, fs::last_write_time(path) - std::chrono::hours(24));
    return fs::last_write_time(path);
}

// While the object exists, no file may grow, so each write that adds data fails
// just as it would on a full disk. Only the soft limit is lowered, which the
// process can increase again without privileges, and SIGXFSZ is ignored,
// causing write() to fail with EFBIG rather than terminating the process via
// the signal. The limit applies equally to a file to which stdout or stderr is
// redirected, so any output printed during its existence is lost there, and
// nothing should be checked before its removal.
struct ZeroFileSizeLimit {
    rlimit saved_limit{};
    void (*saved_handler)(int) = SIG_DFL;

    ZeroFileSizeLimit() {
        REQUIRE(getrlimit(RLIMIT_FSIZE, &saved_limit) == 0);
        saved_handler = std::signal(SIGXFSZ, SIG_IGN);
        rlimit zero   = saved_limit;
        zero.rlim_cur = 0;
        // In contrast to a REQUIRE, this produces no output when --success is
        // specified.
        if (setrlimit(RLIMIT_FSIZE, &zero) != 0) FAIL("setrlimit(RLIMIT_FSIZE) failed");
    }

    ~ZeroFileSizeLimit() {
        setrlimit(RLIMIT_FSIZE, &saved_limit);
        std::signal(SIGXFSZ, saved_handler);
    }
};

const std::string kOneOutput  = "DP-1 101.60 1920 1080\n";
const std::string kTwoOutputs = "DP-1 101.60 1920 1080\nHDMI-A-1 91.79 1920 1080\n";
const std::string kNoOutput   = "";

} // namespace

// The file may persist from a prior execution and contain precisely what the
// new process computes. Only that which the process has written itself is
// considered unaltered, so its first write still supersedes the file entirely.
TEST_CASE("the first write after start replaces a display-info that already holds the same content") {
    ScratchDir dir;
    const auto path = dir.path / "display-info";
    std::ofstream(path) << kOneOutput;
    const auto left_over = backdate(path);

    DisplayInfoFile file(path, dir.path / "display-info.tmp");
    file.update(kOneOutput);

    CHECK(fs::last_write_time(path) != left_over);
    CHECK(read_file(path) == kOneOutput);
}

// The sole monitor might be in standby when the daemon launches, causing
// display-info to become empty, even though the file from the earlier run still
// lists the monitor. Having written nothing yet must not be confused with
// having written empty content.
TEST_CASE("the first write after start happens even when no output is enabled") {
    ScratchDir dir;
    const auto path = dir.path / "display-info";
    std::ofstream(path) << kOneOutput;

    DisplayInfoFile file(path, dir.path / "display-info.tmp");
    file.update(kNoOutput);

    CHECK(read_file(path) == kNoOutput);
}

// A monitor in standby may disconnect and reconnect repeatedly, every few
// seconds. Each time, the compositor emits `done`, with no output enabled and
// display-info remaining empty. Up to version 1.0.9, each such event replaced
// the file, causing every consumer to process it again.
TEST_CASE("an unchanged display-info is not replaced") {
    ScratchDir dir;
    const auto path = dir.path / "display-info";
    DisplayInfoFile file(path, dir.path / "display-info.tmp");
    file.update(kOneOutput);
    file.update(kNoOutput);
    const auto written = backdate(path);

    file.update(kNoOutput);

    CHECK(fs::last_write_time(path) == written);
}

// A second monitor that is activated brings forth a new line. Preserving
// unaltered content must not prevent such a change.
TEST_CASE("a changed display-info is replaced") {
    ScratchDir dir;
    const auto path = dir.path / "display-info";
    DisplayInfoFile file(path, dir.path / "display-info.tmp");
    file.update(kOneOutput);

    file.update(kTwoOutputs);

    CHECK(read_file(path) == kTwoOutputs);
}

// A monitor that resumes from standby restores the line it held previously. The
// new content is evaluated against the last write, not against any earlier one.
TEST_CASE("content that returns to an earlier state is written again") {
    ScratchDir dir;
    const auto path = dir.path / "display-info";
    DisplayInfoFile file(path, dir.path / "display-info.tmp");
    file.update(kOneOutput);
    file.update(kNoOutput);

    file.update(kOneOutput);

    CHECK(read_file(path) == kOneOutput);
}

// Writing fails, for example, when the cache directory is absent; the daemon
// then issues the message "tmp: No such file or directory", and this test does
// the same. The content has not been written, so the next update with identical
// content must perform the write, or display-info would only appear following
// the next change of the outputs.
TEST_CASE("an update whose write failed is retried with the same content") {
    ScratchDir dir;
    const auto cache_dir = dir.path / "wayland-display-info";
    const auto path      = cache_dir / "display-info";
    DisplayInfoFile file(path, cache_dir / "display-info.tmp");
    file.update(kOneOutput);
    REQUIRE_FALSE(fs::exists(path));

    fs::create_directory(cache_dir);
    file.update(kOneOutput);

    CHECK(read_file(path) == kOneOutput);
}

// A write may also fail after the temporary file has been opened: on a full
// disk or an exhausted quota, write() or close() fails. Without verification of
// the stream, the empty temporary file is renamed over display-info. Up to
// version 1.0.9 the next `done` would replace it again; now that an unchanged
// display-info is no longer replaced, it would stay empty until the outputs
// change. A file size limit of 0 lets the write fail at the same point without
// root privileges. Instead of the daemon's "tmp: No space left on device", the
// test prints "tmp: File too large".
TEST_CASE("a write that fails after opening keeps the previous display-info and is retried with the same content") {
    ScratchDir dir;
    const auto path = dir.path / "display-info";
    DisplayInfoFile file(path, dir.path / "display-info.tmp");
    file.update(kOneOutput);

    {
        const ZeroFileSizeLimit full_disk;
        file.update(kTwoOutputs);
    }
    CHECK(read_file(path) == kOneOutput);

    file.update(kTwoOutputs);
    CHECK(read_file(path) == kTwoOutputs);
}

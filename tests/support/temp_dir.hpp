#pragma once

#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <string_view>
#include <system_error>

namespace http::test {

/// A uniquely named temporary directory, removed with its contents on destruction.
class TempDir {
public:
    TempDir()
        : path_{std::filesystem::temp_directory_path() / unique_name()} {
        std::filesystem::create_directories(path_);
    }

    ~TempDir() {
        std::error_code ec; // Best effort: a destructor must not throw.
        std::filesystem::remove_all(path_, ec);
    }

    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
    TempDir(TempDir&&) = delete;
    TempDir& operator=(TempDir&&) = delete;

    [[nodiscard]] const std::filesystem::path& path() const noexcept { return path_; }

    /// Writes `content` to `relative`, creating parent directories as needed.
    void write(const std::filesystem::path& relative, std::string_view content) const {
        const auto file = path_ / relative;
        std::filesystem::create_directories(file.parent_path());
        std::ofstream out{file, std::ios::binary};
        out.write(content.data(), static_cast<std::streamsize>(content.size()));
    }

    void make_directory(const std::filesystem::path& relative) const {
        std::filesystem::create_directories(path_ / relative);
    }

    /// Creates a symbolic link at `relative` pointing to `target`.
    void symlink(const std::filesystem::path& target, const std::filesystem::path& relative) const {
        std::filesystem::create_symlink(target, path_ / relative);
    }

private:
    static std::string unique_name() {
        std::random_device device;
        std::mt19937_64 rng{device()};
        return "cpp_http_server_test_" + std::to_string(rng());
    }

    std::filesystem::path path_;
};

} // namespace http::test

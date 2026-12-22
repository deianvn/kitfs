#include <kitfs/kitfs.hpp>

#include <filesystem>
#include <iostream>

int main() {
    kitfs::FileSystem fs;
    const auto directory = fs.localResource(std::filesystem::current_path());
    const auto entries = directory.list();
    if (!entries) {
        std::cerr << entries.error().message << '\n';
        return 1;
    }
    for (const auto& entry : *entries) std::cout << entry.name << '\n';
}

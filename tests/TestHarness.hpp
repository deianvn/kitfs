#pragma once

#include <exception>
#include <functional>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace kitfs::test {

    struct TestCase {
        std::string name;
        std::function<void()> fn;
    };

    inline std::vector<TestCase>& registry() {
        static std::vector<TestCase> tests;
        return tests;
    }

    struct Registrar {
        Registrar(std::string name, std::function<void()> fn) {
            registry().push_back({ std::move(name), std::move(fn) });
        }
    };

    inline void fail(const char* file, int line, const std::string& msg) {
        std::ostringstream oss;
        oss << file << ":" << line << ": " << msg;
        throw std::runtime_error(oss.str());
    }

    inline int runAll() {
        int passed = 0;
        int failed = 0;
        for (const auto& t : registry()) {
            try {
                t.fn();
                std::cout << "[PASS] " << t.name << "\n";
                ++passed;
            } catch (const std::exception& ex) {
                std::cerr << "[FAIL] " << t.name << " -> " << ex.what() << "\n";
                ++failed;
            } catch (...) {
                std::cerr << "[FAIL] " << t.name << " -> unknown exception\n";
                ++failed;
            }
        }
        std::cout << "Summary: " << passed << " passed, " << failed << " failed\n";
        return failed == 0 ? 0 : 1;
    }

} // namespace kitfs::test

#define KITFS_TEST(Name)                                                                       \
    static void kitfs_test_##Name();                                                           \
    static ::kitfs::test::Registrar kitfs_reg_##Name(#Name, &kitfs_test_##Name);               \
    static void kitfs_test_##Name()

#define CHECK(Cond)                                                                            \
    do {                                                                                       \
        if (!(Cond))                                                                           \
            ::kitfs::test::fail(__FILE__, __LINE__, std::string("Check failed: ") + #Cond);    \
    } while (false)

#define CHECK_MSG(Cond, Msg)                                                                   \
    do {                                                                                       \
        if (!(Cond))                                                                           \
            ::kitfs::test::fail(__FILE__, __LINE__, std::string(Msg));                         \
    } while (false)

#define CHECK_EQ(A, B)                                                                         \
    do {                                                                                       \
        const auto _a = (A);                                                                   \
        const auto _b = (B);                                                                   \
        if (!(_a == _b)) {                                                                     \
            std::ostringstream _oss;                                                           \
            _oss << "Check failed: " << #A << " == " << #B << " (got '" << _a << "' vs '"      \
                 << _b << "')";                                                                \
            ::kitfs::test::fail(__FILE__, __LINE__, _oss.str());                               \
        }                                                                                      \
    } while (false)

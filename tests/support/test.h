// 小さなテスト用の補助。TEST ごとに ctest へ登録される(tests/CMakeLists.txt)。
#pragma once

#include <iostream>
#include <string_view>
#include <vector>

namespace iv::test {

struct Case {
    std::string_view name;
    void (*run)();
};

inline std::vector<Case>& Cases()
{
    static std::vector<Case> cases;
    return cases;
}

inline int failures = 0;

struct Register {
    Register(std::string_view name, void (*run)()) { Cases().push_back({name, run}); }
};

inline bool Check(bool ok, const char* expression, const char* file, int line)
{
    if (!ok) {
        ++failures;
        std::cerr << file << "(" << line << "): " << expression << "\n";
    }
    return ok;
}

template <class A, class B>
void CheckEqual(const A& actual, const B& expected, const char* expression, const char* file, int line)
{
    if (!Check(actual == expected, expression, file, line)) {
        if constexpr (requires { std::cerr << actual << expected; })
            std::cerr << "  actual: " << actual << "\n  expected: " << expected << "\n";
    }
}

// 引数はテスト名。省略するとすべて実行する。
inline int Run(int argc, char** argv)
{
    size_t executed = 0;
    for (const Case& c : Cases()) {
        if (argc > 1 && c.name != argv[1]) continue;
        ++executed;
        try {
            c.run();
        } catch (const std::exception& e) {
            ++failures;
            std::cerr << c.name << ": unexpected exception: " << e.what() << "\n";
        }
    }
    if (executed == 0) {
        std::cerr << "no such test\n";
        return 2;
    }
    std::cout << executed << " test(s), " << failures << " failure(s)\n";
    return failures == 0 ? 0 : 1;
}

} // namespace iv::test

#define TEST(name)                                                     \
    static void name();                                                \
    static const iv::test::Register register_##name(#name, name);      \
    static void name()

#define CHECK(expression) iv::test::Check(static_cast<bool>(expression), #expression, __FILE__, __LINE__)
#define CHECK_EQ(actual, expected) \
    iv::test::CheckEqual((actual), (expected), #actual " == " #expected, __FILE__, __LINE__)

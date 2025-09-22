#pragma once

#include <iostream>
#include <source_location>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace yucca::tests
{

struct TestCase final
{
    std::string_view name;
    void (*run)();
};

[[nodiscard]] std::vector<TestCase>& registry();

struct Registrar final
{
    Registrar(std::string_view name, void (*run)());
};

class AssertionFailure final : public std::runtime_error
{
public:
    explicit AssertionFailure(const std::string& message) : std::runtime_error{message} {}
};

template<typename Left, typename Right>
void expect_equal(
    const Left& left,
    const Right& right,
    std::string_view left_expression,
    std::string_view right_expression,
    std::string_view file,
    int line
)
{
    if(left == right)
    {
        return;
    }

    std::ostringstream message;
    message << file << ':' << line << " expected " << left_expression << " == " << right_expression;
    throw AssertionFailure{message.str()};
}

void expect_true(bool value, std::string_view expression, std::string_view file, int line);

} // namespace yucca::tests

namespace yucca::core
{
class LayoutEngine;
} // namespace yucca::core

namespace yucca::tests
{

/// Throws `AssertionFailure` listing every invariant violation reported by
/// `engine.check_invariants()`. Tests call this after every layout mutation
/// so structural bugs surface immediately at the offending step rather than
/// later as a derived placement assertion failure. The default argument
/// `std::source_location::current()` captures the call site (file + line)
/// at the caller, so `YUCCA_EXPECT_INVARIANTS(engine)` is now just a
/// trivial alias kept around for grep-ability -- a direct
/// `yucca::tests::expect_invariants(engine)` call has identical
/// behaviour.
void expect_invariants(
    const yucca::core::LayoutEngine& engine,
    std::source_location location = std::source_location::current()
);

} // namespace yucca::tests

inline constexpr auto YUCCA_EXPECT_INVARIANTS =
    [](const ::yucca::core::LayoutEngine& engine,
       std::source_location location = std::source_location::current())
{
    ::yucca::tests::expect_invariants(engine, location);
};

#define YUCCA_TEST(name)                                                                           \
    namespace                                                                                      \
    {                                                                                              \
    struct name##_test final                                                                       \
    {                                                                                              \
        static void run();                                                                         \
    };                                                                                             \
    const ::yucca::tests::Registrar name##_registrar{#name, &name##_test::run};                    \
    }                                                                                              \
    void name##_test::run()

#define YUCCA_EXPECT_TRUE(expression)                                                              \
    ::yucca::tests::expect_true(static_cast<bool>(expression), #expression, __FILE__, __LINE__)

#define YUCCA_EXPECT_EQ(left, right)                                                               \
    ::yucca::tests::expect_equal((left), (right), #left, #right, __FILE__, __LINE__)

#include "yucca/core/layout.hpp"

#include <exception>
#include <iostream>
#include <source_location>
#include <sstream>
#include <string_view>
#include <vector>

#include "test_support.hpp"

namespace yucca::tests
{

std::vector<TestCase>& registry()
{
    static std::vector<TestCase> tests;
    return tests;
}

Registrar::Registrar(std::string_view name, void (*run)())
{
    registry().push_back(TestCase{.name = name, .run = run});
}

void expect_true(bool value, std::string_view expression, std::string_view file, int line)
{
    if(value)
    {
        return;
    }

    std::ostringstream message;
    message << file << ':' << line << " expected true: " << expression;
    throw AssertionFailure{message.str()};
}

void expect_invariants(const yucca::core::LayoutEngine& engine, std::source_location location)
{
    const auto violations = engine.check_invariants();
    if(violations.empty())
    {
        return;
    }
    std::ostringstream message;
    message << location.file_name() << ':' << location.line() << " layout invariants violated ("
            << violations.size() << "):";
    for(const auto& violation : violations)
    {
        message << "\n  - " << violation;
    }
    throw AssertionFailure{message.str()};
}

} // namespace yucca::tests

int main()
{
    int failures = 0;
    for(const auto& test : yucca::tests::registry())
    {
        try
        {
            test.run();
            std::cout << "[pass] " << test.name << '\n';
        }
        catch(const yucca::tests::AssertionFailure& failure)
        {
            ++failures;
            std::cerr << "[fail] " << test.name << ": " << failure.what() << '\n';
        }
        catch(const std::exception& exception)
        {
            ++failures;
            std::cerr << "[fail] " << test.name << ": unexpected exception: " << exception.what()
                      << '\n';
        }
    }

    if(failures != 0)
    {
        std::cerr << failures << " test(s) failed\n";
        return 1;
    }
    return 0;
}

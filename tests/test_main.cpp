#include "test_framework.hpp"

#include <exception>
#include <iostream>

int main() {
    int passed = 0;
    int failed = 0;

    for (const auto& tc : miniredis::test::registry()) {
        try {
            tc.fn();
            std::cout << "[PASS] " << tc.name << std::endl;
            ++passed;
        } catch (const std::exception& ex) {
            std::cout << "[FAIL] " << tc.name << " -> " << ex.what() << std::endl;
            ++failed;
        }
    }

    std::cout << "\nSummary: " << passed << " passed, " << failed << " failed.\n";
    return failed == 0 ? 0 : 1;
}

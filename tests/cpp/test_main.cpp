#include <exception>
#include <iostream>
#include <stdexcept>
#include <string>

void run_protocol_tests();
void run_manager_tests();

namespace {
int passed = 0;
int failed = 0;
}

void check(bool condition, const char *expression, int line) {
    if (!condition) {
        throw std::runtime_error("line " + std::to_string(line) + ": " + expression);
    }
}

void run_case(const char *name, void (*test)()) {
    try {
        test();
        ++passed;
        std::cout << "PASS " << name << '\n';
    } catch (const std::exception &error) {
        ++failed;
        std::cerr << "FAIL " << name << ": " << error.what() << '\n';
    }
}

int main() {
    run_protocol_tests();
    run_manager_tests();
    std::cout << passed << " passed, " << failed << " failed\n";
    return failed != 0;
}

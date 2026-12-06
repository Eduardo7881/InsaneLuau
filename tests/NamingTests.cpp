#include "InsaneLuau/Naming.hpp"

#include <iostream>
#include <string>

namespace {
int failures = 0;
#define CHECK(c) do { if (!(c)) { std::cerr << "FAIL " << __LINE__ << "\n"; ++failures; } } while (0)

void testSanitize() {
    using namespace insaneluau::naming;
    CHECK(sanitizeIdentifier("hello world") == "hello_world");
    CHECK(sanitizeIdentifier("1abc") == "v_1abc");
    CHECK(sanitizeIdentifier("while") == "while_");
    CHECK(sanitizeIdentifier("_") == "value");
    CHECK(sanitizeIdentifier("---") == "value");
    CHECK(isValidIdentifier(sanitizeIdentifier("---")));
    CHECK(isValidIdentifier("x"));
    CHECK(!isValidIdentifier("for"));
}

void testUniquify() {
    insaneluau::naming::NamingContext c;
    CHECK(c.reserve("x") == "x");
    CHECK(c.reserve("x") != "x");
    CHECK(c.reserve("x").find("x") == 0);
}

void testLoopIndex() {
    insaneluau::naming::NamingContext c;
    CHECK(c.suggestForLoopIndex() == "i");
    CHECK(c.suggestForLoopIndex() == "j");
    CHECK(c.suggestForLoopIndex() == "k");
}

void testGenericFor() {
    insaneluau::naming::NamingContext c;
    std::string k, v;
    c.suggestForGenericFor(k, v);
    CHECK(k == "key");
    CHECK(v == "value");
}

} // namespace

int main() {
    testSanitize();
    testUniquify();
    testLoopIndex();
    testGenericFor();
    if (failures) { std::cerr << failures << " failures\n"; return 1; }
    std::cout << "All naming tests passed\n";
    return 0;
}

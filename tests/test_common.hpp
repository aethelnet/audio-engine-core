#pragma once

#undef NDEBUG
#include <cassert>
#include <cstdlib>
#include <iostream>

#define TEST_CHECK(expr) \
    do { \
        if (!(expr)) { \
            std::cerr << "Assertion failed at " << __FILE__ << ":" << __LINE__ << ": " << #expr << std::endl; \
            std::abort(); \
        } \
    } while (0)

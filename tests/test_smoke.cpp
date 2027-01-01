#include "ux/core/version.hpp"

#include <iostream>

int main() {
    if (ux::core::version() != "0.1.1") {
        std::cerr << "unexpected version: " << ux::core::version() << "\n";
        return 1;
    }
    return 0;
}

// SPDX-License-Identifier: MIT
#include <roots/intelligence.hpp>
#include <iostream>
int main(int argc, char** argv) {
    if (argc != 2 && argc != 3) { std::cerr << "usage: roots-think PROMPT [WEIGHTS_PATH]\n"; return 2; }
    try {
        roots::llm_ptr mind;
        if (argc == 3) {
            auto weights = mind->weights(argv[2]);
            std::cerr << "model mapped at " << static_cast<const void*>(weights.data()) << ", " << weights.size() << " bytes\n";
        }
        std::cout << mind->think(argv[1]) << '\n';
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}

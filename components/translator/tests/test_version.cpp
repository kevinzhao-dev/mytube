#include "version.h"

#include <iostream>
#include <string>

int main() {
    if (std::string(vt::project_name()) != "video-translator") {
        std::cerr << "unexpected project name: " << vt::project_name() << "\n";
        return 1;
    }

    if (std::string(vt::project_version()).empty()) {
        std::cerr << "project version should not be empty\n";
        return 1;
    }

    return 0;
}

// What tw-test takes on its command line that tw does not know (see MoreOptions in cli/cli.h).
#pragma once

#include <string>
#include <vector>

namespace tw::cli {

// The names of these options, for whoever makes sure that another program does not have them.
std::vector<std::wstring> testOptionNames();

}   // namespace tw::cli

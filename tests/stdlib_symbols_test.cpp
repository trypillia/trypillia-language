// The semantic analyzer has its own list of the standard library's names (StdLib::registerSymbols),
// separate from the natives the VM registers (StdLib::registerAll). A native the analyzer does not
// know is reported as an undefined variable, so the two must stay in step: every global the VM
// defines has to be known to the analyzer. Names starting with "__" are internal helpers the VM
// looks up itself (e.g. __promise_then); scripts do not call them, so they are left out.

#include <algorithm>
#include <iostream>
#include <string>
#include <vector>

#include "../src/frontend/symbol/SymbolTable.h"
#include "../src/native/StdLib.h"
#include "../src/vm/core/VM.h"

int main()
{
    VM vm;
    StdLib::registerAll(&vm);

    SymbolTable symbols;
    StdLib::registerSymbols(&symbols);
    const auto &known = symbols.getSymbols();

    std::vector<std::string> missing;
    for (const auto &entry : vm.globals)
    {
        if (entry.first.rfind("__", 0) == 0)
            continue;
        if (!known.count(entry.first))
            missing.push_back(entry.first);
    }
    std::sort(missing.begin(), missing.end());

    if (!missing.empty())
    {
        std::cout << "not ok 1 - the analyzer does not know " << missing.size() << " native(s) the VM defines:"
                  << std::endl;
        for (const auto &name : missing)
            std::cout << "#   " << name << std::endl;
        return 1;
    }

    std::cout << "ok 1 - the analyzer knows all " << vm.globals.size() << " globals the VM defines" << std::endl;
    std::cout << "1..1" << std::endl;
    return 0;
}

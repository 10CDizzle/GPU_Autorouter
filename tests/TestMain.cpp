// The tests' main(). The core library has no wxWidgets dependency, so no
// wxApp needs to be initialised for the tests.
#define CATCH_CONFIG_RUNNER
#include "catch2/catch.hpp"
#include "../tools/NoErrorDialogs.h"

int main(int argc, char* argv[])
{
    DisableErrorDialogs(); // failures go to stderr, never to a message box
    return Catch::Session().run(argc, argv);
}

#include <cnetmod/config.hpp>

import std;
import cnetmod.core;
import cnetboot.bootstrap.application;

auto main(int argc, char** argv) -> int
{
    cnetmod::net_init network;
    return cnetboot::bootstrap::dispatch_cli(argc, argv);
}

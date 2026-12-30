#include "gcrt/frontend.hpp"
#include "ui/menu.hpp"
#ifdef FFCC_TEST_HOOKS
#include "test_party.hpp"
#endif

int main(int argc, char** argv) {
    gcrt::GameInfo game{"Final Fantasy Crystal Chronicles", 448, {}, "GCCE01.symbols.txt", "GCCE01.cfg"};
#ifdef FFCC_TEST_HOOKS
    game.retrace = test_party;
#endif
    game.present_thread = true;
    game.menu = fn_menu();
    return gcrt::run_frontend(game, argc, argv);
}

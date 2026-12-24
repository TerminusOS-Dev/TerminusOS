#include "terminus.h"

void cmd_panic() {
    panic("Manually triggered by user");
}
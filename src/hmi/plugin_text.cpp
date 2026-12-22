// iDrive plugin: the texts shown in iDrive
#include "plugin.hpp"

namespace plug __attribute__((visibility("hidden"))) {

unsigned holdText(unsigned text) {
    for(unsigned i=0;i<sizeof(kHoldPadOf)/sizeof(kHoldPadOf[0]);++i)if(kHoldPadOf[i]==text)return kHoldPadFirst+i;
    return text;
}

}  // namespace plug

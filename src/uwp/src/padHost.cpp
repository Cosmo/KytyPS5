#include "padHost.h"

#include <mutex>

namespace Kyty::Uwp::Pad {

namespace {


bool Valid(int player) {
	return player >= 0 && player < MAX_PLAYERS;
}


	}
}

void SetPlayerState(int player, const HostPadState& state) {
	}
}

}

}

} // namespace Kyty::Uwp::Pad

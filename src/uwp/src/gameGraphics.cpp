	// V-Sync is the PC's (see the settings page).
	if (!IsXbox()) {
		AddSwitch(
		    tiles, explanation, L"V-Sync", settings->vsync,
		    [settings, save](bool on) {
			    settings->vsync = on;
			    Config::SetPresentMode(on ? Config::PresentMode::Fifo : Config::PresentMode::Mailbox);
			    save();
		    },
		    {L"Syncs each frame to the display's refresh for smooth, even motion, at the cost of slightly higher input latency.",
		     L"When off, frames are shown as soon as they're ready, with lower latency."});
	}

	// Each guest draw sets its root signature, pipeline and targets again (RenderExecutor), and its viewports and other dynamic
	// state when they differ from the list's: those are forgotten here.
	command.InvalidateDrawState();

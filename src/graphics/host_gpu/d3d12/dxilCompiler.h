	// WaveReadLaneAt with a lane number that differs from lane to lane (shader model 6.7 and later).
	[[nodiscard]] bool SupportsDivergentLaneIndex() const noexcept;
	// Wave operations that include a pixel shader's helper lanes (shader model 6.7 and later).
	[[nodiscard]] bool SupportsHelperLanesInWaveOps() const noexcept;

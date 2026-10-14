	features.lane_shuffle_loop   = !m_compiler.SupportsDivergentLaneIndex(); // (below shader model 6.7 a lane shuffle needs the same lane number in every lane)
	features.wave_ops_without_helper_lanes = !m_compiler.SupportsHelperLanesInWaveOps();
// Does the SPIR-V use OpGroupNonUniformBallot or OpGroupNonUniformBallotFindLSB (the waterfall loops of the pixel shaders that hung the GPU)?
static bool UsesBallot(std::span<const uint32_t> spirv) {
	for (size_t i = 5; i < spirv.size();) {
		const uint32_t opcode = spirv[i] & 0xffffu;
		const uint32_t count  = spirv[i] >> 16u;
		if (opcode == 339u || opcode == 343u) {
			return true;
		}
		if (count == 0) {
			break;
		}
		i += count;
	}
	return false;
}

	linked.watched = linked.overridden || (ps && Config::GpuHangExitSeconds() != 0 && UsesBallot(*pixel.spirv));
	if (linked.watched) {
		// the watchdog (gpu_hang_exit_seconds) logs how many draws of this pipeline finished
		D3D12::GetGpuTrace().Watch(&pipeline->trace);
		Log::WriteToConsoleAndLog(fmt::format("GPU watchdog: watching {}{}\n", std::string(pipeline->trace.name.begin(), pipeline->trace.name.end()),
		                                      linked.overridden ? " (shader override)" : " (its pixel shader uses a ballot)"));

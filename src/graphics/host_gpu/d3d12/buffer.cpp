	const auto result = graphics.CreateMakingRoom(size, [&]() {
		return graphics.allocator->CreateResource(&allocation, &desc, D3D12_RESOURCE_STATE_COMMON, nullptr, &m_allocation, IID_NULL, nullptr);
	});

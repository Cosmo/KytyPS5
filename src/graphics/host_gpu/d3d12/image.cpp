	const auto result = m_graphics.CreateMakingRoom(m_graphics.device->GetResourceAllocationInfo(0, 1, &desc).SizeInBytes, [&]() {
		return m_graphics.allocator->CreateResource(&allocation, &desc, initial, nullptr, &resource.allocation, IID_NULL, nullptr);
	});
		const auto result  = m_graphics.CreateMakingRoom(m_graphics.device->GetResourceAllocationInfo(0, 1, &desc).SizeInBytes, [&]() {
			return m_graphics.allocator->CreateResource(&allocation, &desc, initial, nullptr, &copy.allocation, IID_NULL, nullptr);
		});

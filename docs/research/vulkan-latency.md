# Driver pacing through Vulkan

Checked 2026-12-12 against the project's Vulkan-Headers v1.4.368, Apache-2.0 OR MIT (see THIRD_PARTY_NOTICES.md).
The Khronos reference pages describe Vulkan under CC BY 4.0. Vendor product pages are copyright their publishers.
Only interface facts were used.

- Explicit frame attribution requires revision 3 of NVIDIA's device extension. Nonzero submit IDs may repeat but
  cannot decrease on one queue. WSI present IDs strictly increase on one swapchain. The application can choose the
  same number in both domains. [Reflex extension](https://docs.vulkan.org/refpages/latest/refpages/source/VK_NV_low_latency2.html),
  [submit attribution](https://docs.vulkan.org/refpages/latest/refpages/source/VkLatencySubmissionPresentIdNV.html),
  [WSI identifiers](https://docs.vulkan.org/refpages/latest/refpages/source/VkPresentIdKHR.html).
- Reflex aligns CPU work to the GPU. Its sleep signals a timeline semaphore. Boost is a separate driver hint.
  [NVIDIA Reflex](https://developer.nvidia.com/performance-rendering-tools/reflex).
- AMD revision 1 has a device feature and accepts input and present notifications with a shared frame index.
  The optional limiter takes zero for uncapped. [Khronos extension](https://docs.vulkan.org/refpages/latest/refpages/source/VK_AMD_anti_lag.html),
  [AMD GPUOpen](https://gpuopen.com/anti-lag-2/).
- The owner's old port (MIT, cf470a7, notes/plano-19-frame-gen-reflex-menu.md) used Vulkan Reflex. The plano-17
  menu measurement summarized in plano-29 gave 39.6 ms off and 38.1 ms on. Its 1.5 ms difference missed the
  4 ms adoption threshold. No implementation material was imported.

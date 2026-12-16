#pragma once

// Sound and microphone always use the default devices of Windows, never the communications devices.
// A Bluetooth headset therefore only switches to its hands-free (call) mode when Windows has it set as the
// default microphone.
namespace audio {

// Call before MH_EnableHook(MH_ALL_HOOKS).
void Install();

}  // namespace audio

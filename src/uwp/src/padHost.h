#ifndef EMULATOR_SRC_UWP_PADHOST_H_
#define EMULATOR_SRC_UWP_PADHOST_H_

#include <array>
#include <cstdint>
#include <vector>

// The controller state the app's input code (input.cpp) hands to whoever consumes it: up to four local players, each with a PS5 pad state
// already mapped from the Xbox controller, and what the game asks of the controller in return (rumble, adaptive trigger resistance).
// padHost.cpp forwards each player's state to the pad of the player's user in the emulator's controller library (as host input) and reads the
// game's rumble requests from it.
namespace Kyty::Uwp::Pad {

constexpr int MAX_PLAYERS = 4;

// PS5 pad button bits (the same values as the emulator's controller library).
constexpr uint32_t PAD_BUTTON_L3        = 0x00000002;
constexpr uint32_t PAD_BUTTON_R3        = 0x00000004;
constexpr uint32_t PAD_BUTTON_OPTIONS   = 0x00000008;
constexpr uint32_t PAD_BUTTON_UP        = 0x00000010;
constexpr uint32_t PAD_BUTTON_RIGHT     = 0x00000020;
constexpr uint32_t PAD_BUTTON_DOWN      = 0x00000040;
constexpr uint32_t PAD_BUTTON_LEFT      = 0x00000080;
constexpr uint32_t PAD_BUTTON_L2        = 0x00000100;
constexpr uint32_t PAD_BUTTON_R2        = 0x00000200;
constexpr uint32_t PAD_BUTTON_L1        = 0x00000400;
constexpr uint32_t PAD_BUTTON_R1        = 0x00000800;
constexpr uint32_t PAD_BUTTON_TRIANGLE  = 0x00001000;
constexpr uint32_t PAD_BUTTON_CIRCLE    = 0x00002000;
constexpr uint32_t PAD_BUTTON_CROSS     = 0x00004000;
constexpr uint32_t PAD_BUTTON_SQUARE    = 0x00008000;
constexpr uint32_t PAD_BUTTON_TOUCH_PAD = 0x00100000;

enum class Axis { LeftX = 0, LeftY = 1, RightX = 2, RightY = 3, TriggerLeft = 4, TriggerRight = 5, AxisMax };

// A host controller's state, already mapped to the PS5 pad.
struct HostPadState {
	uint32_t               buttons = 0;
	std::array<uint8_t, 6> axes {128, 128, 128, 128, 0, 0}; // in Axis order; triggers set L2/R2
	// Up to two fingers on the touchpad; x and y in 0..1 from the top left. They don't click: the click is PAD_BUTTON_TOUCH_PAD alone.
	bool  touch    = false;
	float touch_x  = 0.5f;
	float touch_y  = 0.5f;
	bool  touch2   = false;
	float touch2_x = 0.5f;
	float touch2_y = 0.5f;
	// Emulated motion: the pad's angle, set by where a stick points, -1..1 like the PS5 stick axes (x to the right, y down); full deflection is
	// 180 degrees, 0 is at rest. tilt_y tips the pad forward or back, tilt_x leans it to a side, turn turns it to a side as it lies.
	float tilt_x = 0.0f;
	float tilt_y = 0.0f;
	float turn   = 0.0f;

	bool operator==(const HostPadState&) const = default;
};

// What the game asks of a player's controller.
struct HostPadFeedback {
	uint8_t large_motor = 0;
	uint8_t small_motor = 0;
	// The adaptive triggers (left, right) where they are now: the resistance while a trigger moves and the vibration while it is held (0..255;
	// 0 without an effect), the vibration's frequency in Hz, and how often a weapon effect has fired (a change is a shot).
	std::array<uint8_t, 2>  trigger_resistance {};
	std::array<uint8_t, 2>  trigger_vibration {};
	std::array<uint8_t, 2>  trigger_frequency {};
	std::array<uint32_t, 2> trigger_shots {};
	// The DualSense's haptic feedback as a bump now (left, right actuator; 0..255): a short pulse at each of its attacks.
	uint8_t haptic_left  = 0;
	uint8_t haptic_right = 0;
	// For a DualSense over the network (dsu.h): the light bar's colour (false: none set) and the adaptive triggers' effects as the DualSense's
	// 11-byte blocks (left, right).
	bool                                   light_bar_set = false;
	std::array<uint8_t, 3>                 light_bar {};
	std::array<std::array<uint8_t, 11>, 2> trigger_blocks {};
};

// A macro's part of player 1's pad (macros.h): its buttons are pressed on top of the controller's (L2 and R2 as full presses), and a stick it
// sets replaces the controller's stick until it lets go (x and y as the pad's axes, 0..255, y down).
struct MacroPad {
	uint32_t                buttons = 0;
	std::array<bool, 2>     stick_set {}; // left, right
	std::array<uint8_t, 4>  sticks {128, 128, 128, 128}; // left x, left y, right x, right y

	bool operator==(const MacroPad&) const = default;
};
void SetMacroPad(const MacroPad& pad);

// A press a macro sent the game (on player 1's pad), for the overlay's controller panel: its buttons (pressed together), or a stick's move
// (`stick` 0 left, 1 right, toward `direction` in eighths clockwise from up: a stick more than a quarter of the way out, a new move when it
// turns to another eighth); whether it is still held, and how long it was held.
struct RecentPress {
	uint32_t buttons   = 0;
	int      stick     = -1;
	int      direction = 0;
	bool     held      = false;
	uint64_t held_ms   = 0;
};
constexpr size_t RECENT_PRESSES = 16;
// The macro's last presses, oldest first; the oldest go when more come.
[[nodiscard]] std::vector<RecentPress> MacroPresses();

void                          SetPlayerConnected(int player, bool connected);
void                          SetPlayerState(int player, const HostPadState& state);
// Called on every poll: moves the emulated motion one step toward the angle of the player's last state, so that the game's motion sensors
// follow a stick that is held still too.
void                          StepPlayerMotion(int player);
// A real controller's motion sensors (a DSU controller's, dsu.h): accelerometer in m/s² and gyroscope in rad/s in the pad's frame (x right,
// y up, z toward the player), at `time` (microseconds, QueryPerformanceCounter). While they keep coming, the emulated motion stays off.
void                          SetPlayerMotion(int player, const std::array<float, 3>& accel, const std::array<float, 3>& gyro, uint64_t time);
[[nodiscard]] HostPadFeedback GetPlayerFeedback(int player);

} // namespace Kyty::Uwp::Pad

#endif // EMULATOR_SRC_UWP_PADHOST_H_

#pragma once

#include <functional>
#include <string>

// Timing and coordination of the wireless Android Auto reconnect after a system resume.
//
// dash calls begin() when logind reports the resume. Every stage marked after that is logged once
// as "[Resume] +<ms> ms: <stage>", relative to begin(). The cycle ends at the first video frame
// (or when dash calls finish()), and a one-line summary of all stages is logged.
// Outside a resume cycle all calls are cheap no-ops, so the markers can stay in hot paths.

namespace openauto
{
namespace resume
{

// Stage names shared by openauto and dash (so the summary uses the same words everywhere).
constexpr const char* kSignal = "resume signal received";
constexpr const char* kListenerOpen = "Android Auto listener reopened (port 5000)";
constexpr const char* kPhoneBluetooth = "phone connected over Bluetooth";
constexpr const char* kSocketInfoHeld = "socket info held back (waiting for hotspot/audio)";
constexpr const char* kSocketInfoSent = "hotspot IP/port sent to phone";
constexpr const char* kCredentialsSent = "Wi-Fi credentials sent to phone";
constexpr const char* kPhoneTcp = "phone opened Android Auto connection";
constexpr const char* kHandshake = "Android Auto handshake done";
constexpr const char* kFirstVideoFrame = "first video frame";

void begin();
void mark(const std::string& stage);
bool reached(const std::string& stage);
bool active();
long long elapsedMs();
void finish(const std::string& reason);

// Extra condition for sending the hotspot IP/port to the phone (dash uses it to hold the phone
// back until the audio chain is rebuilt). Without a gate, or outside a resume cycle, it is open.
void setSocketInfoGate(std::function<bool()> gate);
bool socketInfoAllowed();

}
}

// ---------------------------------------------------------------------------
// NNL_SyncBox_trigger_example.cpp
//
// Minimal, dependency-free C++ example for talking to a NordicNeuroLab (NNL)
// SyncBox over USB in "Computer Controlled" mode, using the Windows serial
// (COM port) API. It implements the exact same wire protocol as NordicNeuroLab's
// own reference Python module (NordicNeuroLab.py / py_syncbox):
//   https://github.com/nordicneurolab/py_syncbox
//
// Prerequisite on the SyncBox itself: set its USB mode to "Serial" in the
// on-device menu. Plain USB in "Serial" mode does NOT stream scanner TTL
// pulses as free-form serial bytes - the host must first switch the box into
// Computer Mode with the 'C' command below, then send a configuration
// payload, before it will report triggers/responses as single ASCII bytes.
//
// Protocol summary (baud rate 57600, 8 data bits, no parity, 1 stop bit):
//   'C'                      -> Enter Computer Mode.      Echoes back 'C'.
//   'R'                      -> Begin Configure sequence. Echoes back 'R'.
//   <48-byte payload>        -> 12 x 4-ASCII-digit fields (see buildPayload).
//                               Echoed back verbatim.
//   'S'                      -> Start session.            Echoes back 'S'.
//   'A'                      -> Stop session.              Echoes back 'A'.
//   'D'                      -> Return to Manual Mode.     Echoes back 'D'.
//
// While a session is running, the box asynchronously sends single bytes:
//   's'  scanner trigger (volume/slice pulse, depending on configuration)
//   'a'  ResponseGrips left thumb
//   'b'  ResponseGrips left index
//   'c'  ResponseGrips right index
//   'd'  ResponseGrips right thumb
//
// Build (MSVC):   cl /EHsc /nologo NNL_SyncBox_trigger_example.cpp
// Build (MinGW):  g++ -std=c++17 -O2 NNL_SyncBox_trigger_example.cpp -o nnl_syncbox.exe -luser32
// ---------------------------------------------------------------------------

#include <windows.h>
#pragma comment(lib, "user32.lib")  // for GetAsyncKeyState

#include <chrono>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

constexpr DWORD kBaudRate = CBR_57600;
constexpr DWORD kCommandTimeoutMs = 500;   // matches the Python default timeout
constexpr size_t kConfigureFieldCount = 12;
constexpr size_t kConfigurePayloadSize = kConfigureFieldCount * 4;  // 48 bytes

// SyncBox configuration - mirrors the dataclass fields in NordicNeuroLab.py.
struct SyncBoxConfig {
    int num_volumes = 5;
    int num_slices = 87;
    int trigger_slice = 1;
    int trigger_volume = 1;
    int pulse_length = 100;   // ms
    int TR_time = 2000;       // ms, only used in simulation mode
    int optional_trigger_slice = 0;
    int optional_trigger_volume = 0;
    bool simulation = false;  // false = wait for real scanner TTLs
};

// Encodes an integer (0-9999) as 4 zero-padded ASCII digits, as required by
// the SyncBox configuration protocol (e.g. 5 -> "0005").
std::string intToField(int value) {
    if (value < 0 || value > 9999) {
        throw std::out_of_range("SyncBox config values must be in [0, 9999]");
    }
    char buf[5];
    std::snprintf(buf, sizeof(buf), "%04d", value);
    return std::string(buf, 4);
}

std::string buildConfigurePayload(const SyncBoxConfig& cfg) {
    std::string payload;
    payload.reserve(kConfigurePayloadSize);
    payload += "0000";                                  // dummy
    payload += intToField(cfg.num_volumes);
    payload += intToField(cfg.num_slices);
    payload += intToField(cfg.pulse_length);
    payload += intToField(cfg.TR_time);
    payload += intToField(cfg.trigger_slice);
    payload += intToField(cfg.trigger_volume);
    payload += "0000";                                  // dummy
    payload += "0000";                                  // dummy
    payload += intToField(cfg.optional_trigger_slice);
    payload += intToField(cfg.optional_trigger_volume);
    payload += intToField(cfg.simulation ? 0 : 1);       // 1 = synchronization, 0 = simulation
    return payload;
}

// Thin RAII wrapper around a Win32 COM port handle configured for the
// SyncBox's serial protocol.
class SerialPort {
public:
    explicit SerialPort(const std::string& portName) {
        // "\\\\.\\COMn" form is required for COM10 and above.
        std::string path = "\\\\.\\" + portName;
        handle_ = CreateFileA(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                               OPEN_EXISTING, 0, nullptr);
        if (handle_ == INVALID_HANDLE_VALUE) {
            throw std::runtime_error("Could not open " + portName);
        }

        DCB dcb{};
        dcb.DCBlength = sizeof(DCB);
        if (!GetCommState(handle_, &dcb)) {
            CloseHandle(handle_);
            throw std::runtime_error("GetCommState failed for " + portName);
        }
        dcb.BaudRate = kBaudRate;
        dcb.ByteSize = 8;
        dcb.Parity = NOPARITY;
        dcb.StopBits = ONESTOPBIT;
        dcb.fBinary = TRUE;
        if (!SetCommState(handle_, &dcb)) {
            CloseHandle(handle_);
            throw std::runtime_error("SetCommState failed for " + portName);
        }

        setTimeouts(kCommandTimeoutMs);
    }

    ~SerialPort() {
        if (handle_ != INVALID_HANDLE_VALUE) {
            CloseHandle(handle_);
        }
    }

    SerialPort(const SerialPort&) = delete;
    SerialPort& operator=(const SerialPort&) = delete;

    // Reconfigures read timeouts. `totalTimeoutMs == 0` makes reads
    // non-blocking (returns immediately with whatever is available).
    void setTimeouts(DWORD totalTimeoutMs) {
        COMMTIMEOUTS timeouts{};
        if (totalTimeoutMs == 0) {
            timeouts.ReadIntervalTimeout = MAXDWORD;  // non-blocking poll
        } else {
            timeouts.ReadTotalTimeoutConstant = totalTimeoutMs;
        }
        timeouts.ReadTotalTimeoutMultiplier = 0;
        timeouts.WriteTotalTimeoutConstant = kCommandTimeoutMs;
        timeouts.WriteTotalTimeoutMultiplier = 0;
        if (!SetCommTimeouts(handle_, &timeouts)) {
            throw std::runtime_error("SetCommTimeouts failed");
        }
    }

    void write(const std::string& data) {
        DWORD written = 0;
        if (!WriteFile(handle_, data.data(), static_cast<DWORD>(data.size()), &written, nullptr) ||
            written != data.size()) {
            throw std::runtime_error("WriteFile failed or incomplete");
        }
    }

    // Reads up to `maxBytes`, blocking at most the currently configured
    // timeout. Returns whatever was received (may be shorter than requested,
    // or empty on timeout).
    std::string read(size_t maxBytes) {
        std::vector<char> buf(maxBytes);
        DWORD readBytes = 0;
        if (!ReadFile(handle_, buf.data(), static_cast<DWORD>(maxBytes), &readBytes, nullptr)) {
            throw std::runtime_error("ReadFile failed");
        }
        return std::string(buf.data(), readBytes);
    }

private:
    HANDLE handle_ = INVALID_HANDLE_VALUE;
};

class SyncBoxException : public std::runtime_error {
public:
    explicit SyncBoxException(const std::string& msg) : std::runtime_error(msg) {}
};

class SyncBox {
public:
    SyncBox(const std::string& portName, const SyncBoxConfig& cfg)
        : port_(portName), config_(cfg) {
        sendCommandExpectEcho("C", "Failed to enter Computer Mode");
        sendCommandExpectEcho("R", "Failed to start Configure sequence");
        sendCommandExpectEcho(buildConfigurePayload(config_), "Failed to send configuration");
        std::printf("[+] SyncBox configured (volumes=%d, slices=%d, TR=%dms, simulation=%s)\n",
                    config_.num_volumes, config_.num_slices, config_.TR_time,
                    config_.simulation ? "on" : "off");
    }

    ~SyncBox() {
        try {
            stop();
        } catch (...) {
            // best effort on teardown
        }
        try {
            sendCommandExpectEcho("D", "Failed to return to Manual Mode");
        } catch (...) {
        }
    }

    void start() { sendCommandExpectEcho("S", "Failed to start SyncBox session"); }

    void stop() { sendCommandExpectEcho("A", "Failed to stop SyncBox session"); }

    // Non-blocking: returns everything currently buffered (possibly empty).
    std::string readCurrentInputBuffer() {
        port_.setTimeouts(0);
        return port_.read(64);
    }

private:
    void sendCommandExpectEcho(const std::string& payload, const std::string& errorContext) {
        port_.setTimeouts(kCommandTimeoutMs);
        port_.write(payload);
        std::string response = port_.read(payload.size());
        if (response != payload) {
            throw SyncBoxException(errorContext + " (got " + std::to_string(response.size()) +
                                    " of " + std::to_string(payload.size()) + " expected bytes)");
        }
    }

    SerialPort port_;
    SyncBoxConfig config_;
};

bool escapePressed() { return (GetAsyncKeyState(VK_ESCAPE) & 0x8000) != 0; }

}  // namespace

int main(int argc, char** argv) {
    // Usage: nnl_syncbox.exe [COMx]
    std::string portName = argc > 1 ? argv[1] : "COM5";

    SyncBoxConfig cfg;
    cfg.num_volumes = 5;
    cfg.num_slices = 87;
    cfg.trigger_slice = 1;
    cfg.trigger_volume = 1;
    cfg.pulse_length = 100;
    cfg.TR_time = 2000;
    cfg.simulation = false;

    try {
        SyncBox syncBox(portName, cfg);

        std::printf("Starting SyncBox session on %s. Waiting for scanner triggers...\n",
                    portName.c_str());
        std::printf("Press ESC to abort.\n");
        syncBox.start();

        int triggerCount = 0;
        int responseCount = 0;
        auto runStart = std::chrono::steady_clock::now();
        constexpr auto kRunDuration = std::chrono::seconds(10);

        bool firstTriggerSeen = false;
        while (!escapePressed()) {
            std::string chunk = syncBox.readCurrentInputBuffer();
            for (char ch : chunk) {
                switch (ch) {
                    case 's':
                        ++triggerCount;
                        if (!firstTriggerSeen) {
                            firstTriggerSeen = true;
                            runStart = std::chrono::steady_clock::now();  // reset run clock
                            std::printf("[+] First scanner trigger received - starting task\n");
                        }
                        std::printf("[+] Scanner trigger #%d\n", triggerCount);
                        break;
                    case 'a':
                    case 'b':
                    case 'c':
                    case 'd':
                        ++responseCount;
                        std::printf("[+] ResponseGrips button '%c' (#%d)\n", ch, responseCount);
                        break;
                    default:
                        std::printf("[-] Unrecognised byte from SyncBox: 0x%02x\n",
                                    static_cast<unsigned char>(ch));
                        break;
                }
            }

            if (firstTriggerSeen &&
                std::chrono::steady_clock::now() - runStart >= kRunDuration) {
                break;
            }

            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }

        syncBox.stop();
        std::printf("Session finished: %d triggers, %d button responses.\n", triggerCount,
                    responseCount);
        // SyncBox destructor stops the session (if still running) and
        // returns the box to Manual Mode before the port is closed.
    } catch (const std::exception& ex) {
        std::fprintf(stderr,
                     "SyncBox error: %s\n"
                     "Checklist:\n"
                     "  - Is the SyncBox connected via USB and powered on?\n"
                     "  - Is its USB mode set to 'Serial' in the on-device menu?\n"
                     "  - Is the correct COM port passed on the command line?\n"
                     "  - Is another program already holding the COM port open?\n",
                     ex.what());
        return 1;
    }

    return 0;
}

# Psychopy_NNL_trigger

Example code for triggering / listening to a **NordicNeuroLab (NNL) SyncBox**
in "Computer Controlled" mode over a plain USB (serial) connection, for use
in fMRI stimulus-presentation experiments.

Two parallel reference implementations of the same wire protocol are
provided:

- **`Psychopy_NNL_trigger.py`** — a [PsychoPy](https://www.psychopy.org/) experiment example.
- **`NNL_SyncBox_trigger_example.cpp`** — a dependency-free C++ reimplementation using the raw Win32 serial API.

## Background

The NNL SyncBox has a physical/front-panel USB mode switch with (amongst
others) a "Serial" option. When set to "Serial", the box exposes a plain
USB-CDC virtual COM port, but it does **not** stream raw scanner TTL pulses
as generic serial bytes that you could just read with any terminal program.
Instead, the box must first be told — over that same COM port — to switch
into "Computer Controlled" mode using a small command protocol. Only then
will it accept a configuration payload (number of volumes/slices, TR, pulse
length, ...) and start reporting scanner triggers (`s`) and NNL
ResponseGrips button presses (`a`/`b`/`c`/`d`) as single ASCII bytes.

So, in short:
1. On the SyncBox itself: set the USB mode to "Serial" (front panel menu).
2. From the PC: open the COM port and send the `C` (Computer Mode) command.
3. Send the `R` (Configure) command + the 48-byte configuration payload.
4. Send `S` (Start) to begin the session, then read single-byte triggers.
5. Send `A` (Stop) when done, and `D` (Manual Mode) before closing the
   port so the box returns to normal front-panel/standalone operation.

### Protocol summary

Baud rate 57600, 8 data bits, no parity, 1 stop bit.

| Command | Meaning |
|---|---|
| `C` | Enter Computer Mode. Echoes back `C`. |
| `R` + 48-byte payload | Begin Configure sequence (12 × 4-ASCII-digit fields). Echoed back verbatim. |
| `S` | Start session. Echoes back `S`. |
| `A` | Stop session. Echoes back `A`. |
| `D` | Return to Manual Mode. Echoes back `D`. |

While a session is running, the box asynchronously sends single bytes:

| Byte | Meaning |
|---|---|
| `s` | scanner trigger (volume/slice pulse, depending on configuration) |
| `a` | ResponseGrips left thumb |
| `b` | ResponseGrips left index |
| `c` | ResponseGrips right index |
| `d` | ResponseGrips right thumb |

## Files

### `Psychopy_NNL_trigger.py`

Uses a third-party helper module `NordicNeuroLab.py` (download separately,
see links below) and `pyserial`. Key pieces:

- `connect_sync_box()` — opens/configures the SyncBox connection with friendly error diagnostics.
- `poll_events()` — non-blocking poll of buffered bytes each frame, classifying them as a trigger (`s`) or a button response (`a`/`b`/`c`/`d`).
- `wait_for_first_trigger()` — blocks until the first scanner pulse arrives, with an escape-to-abort safety valve, while keeping the PsychoPy window responsive.
- `main()` — opens a window, connects to the SyncBox, starts the session, waits for the first trigger, then runs an example fixation-cross task loop, with a `finally` block that always stops the session and returns the box to Manual Mode.

> **Note on robustness:** a naive implementation that calls `getTrigger(timeout=…)`
> every frame will raise a `SyncBoxException` (and close the connection!)
> every single time no new byte has arrived within the timeout window, which
> happens constantly in a frame loop. This example instead polls
> `readCurrentInputBuffer()`, which simply returns an empty string when
> there is nothing to read, and keeps the connection alive for the whole run.

### `NNL_SyncBox_trigger_example.cpp`

Dependency-free C++ port of the same protocol using the Windows serial
(COM port) API directly (`CreateFileA`/`GetCommState`/`SetCommState`/
`ReadFile`/`WriteFile`). Useful if you need the SyncBox trigger/response
stream inside a non-Python app.

- `SyncBoxConfig` — mirrors the dataclass fields in `NordicNeuroLab.py`.
- `buildConfigurePayload()` — encodes the 12-field, 48-byte zero-padded ASCII configuration payload.
- `SerialPort` — RAII wrapper around the COM port handle (57600 baud, 8N1).
- `SyncBox` — constructor performs the `C` → `R` → config-payload handshake; `start()`/`stop()` send `S`/`A`; destructor best-effort returns the box to Manual Mode (`D`) on teardown.
- `main()` — command-line demo: `nnl_syncbox.exe [COMx]` (defaults to `COM5`), runs an example timed window after the first trigger, printing triggers/button presses to stdout, with ESC-to-abort.

Build:
```
# MSVC
cl /EHsc /nologo NNL_SyncBox_trigger_example.cpp

# MinGW
g++ -std=c++17 -O2 NNL_SyncBox_trigger_example.cpp -o nnl_syncbox.exe -luser32
```

## External resources needed to develop an experiment

- **NordicNeuroLab `py_syncbox`** (official Python SyncBox driver — download
  `NordicNeuroLab.py` from here and place it next to `Psychopy_NNL_trigger.py`):
  https://github.com/nordicneurolab/py_syncbox
- **NordicNeuroLab `syncbox_psychopy_demo`** (official PsychoPy demo this
  example is based on):
  https://github.com/nordicneurolab/syncbox_psychopy_demo
- **PsychoPy** (stimulus-presentation framework, used by the Python example):
  https://www.psychopy.org/
- **PsychoPy documentation**:
  https://psychopy.org/documentation.html
- **pyserial** (serial port library required by `NordicNeuroLab.py`):
  https://pyserial.readthedocs.io/
- **NordicNeuroLab SyncBox product page** (hardware manuals, USB mode
  configuration, ResponseGrips documentation):
  https://nordicneurolab.com/products/nordicneurolab-syncbox
</content>

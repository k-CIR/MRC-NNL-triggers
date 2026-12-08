"""
PsychoPy example: triggering / listening to a NordicNeuroLab (NNL) SyncBox
in "Computer Controlled" mode over a plain USB connection.

Background
----------
The NNL SyncBox has a physical/front-panel USB mode switch with (amongst
others) a "Serial" option. When set to "Serial", the box exposes a plain
USB-CDC virtual COM port, but it does NOT stream raw scanner TTL pulses as
generic serial bytes that you could just read with any terminal program.
Instead, the box must first be told - over that same COM port - to switch
into "Computer Controlled" mode using a small command protocol. Only then
will it accept a configuration payload (number of volumes/slices, TR, pulse
length, ...) and start reporting scanner triggers ('s') and NNL
ResponseGrips button presses ('a'/'b'/'c'/'d') as single ASCII bytes.

So, in short:
  1) On the SyncBox itself: set the USB mode to "Serial" (front panel menu).
  2) From the PC: open the COM port and send the 'C' (Computer Mode) command.
  3) Send the 'R' (Configure) command + the 48-byte configuration payload.
  4) Send 'S' (Start) to begin the session, then read single-byte triggers.
  5) Send 'A' (Stop) when done, and 'D' (Manual Mode) before closing the
     port so the box returns to normal front-panel/standalone operation.

This is exactly what NordicNeuroLab's own ``NordicNeuroLab.py`` helper module
implements (official source):
    https://github.com/nordicneurolab/py_syncbox
and what their PsychoPy demo relies on:
    https://github.com/nordicneurolab/syncbox_psychopy_demo

Install it by downloading ``NordicNeuroLab.py`` from the repo above and
placing it next to this script (it only needs ``pyserial`` installed).

NOTE on robustness: a naive implementation that calls ``getTrigger(timeout=…)``
every frame will raise a ``SyncBoxException`` (and close the connection!)
every single time no new byte has arrived within the timeout window, which
happens constantly in a frame loop. This example instead polls
``readCurrentInputBuffer()``, which simply returns an empty string when
there is nothing to read, and keeps the connection alive for the whole run.
"""

from psychopy import visual, core, event, logging

from NordicNeuroLab import SyncBox, SyncBoxException

# --- Configuration -----------------------------------------------------
# These parameters should match your scanner protocol.
SYNC_BOX_CONFIG = dict(
    num_volumes=5,               # total number of volumes in the run
    num_slices=87,                # number of slices per volume
    trigger_slice=1,              # slice at which to report a trigger
    trigger_volume=1,             # volume at which to start reporting triggers
    pulse_length=100,             # trigger pulse length in ms
    TR_time=2000,                 # TR in ms (only used in simulation mode)
    optional_trigger_slice=0,     # 0 = use trigger_slice, 1 = every slice, 2 = random slice
    optional_trigger_volume=0,    # 0 = use trigger_volume, 1 = every volume, 2 = random volume
    simulation=False,             # True = SyncBox generates its own pulses (bench testing
                                   # without a scanner). False = wait for real scanner TTLs.
    serial_port=None,             # e.g. "COM5"; leave None to auto-detect the SyncBox
)

RUN_DURATION = 10.0  # seconds, example task duration after the first trigger

# Single-byte codes reported by the SyncBox over the serial connection.
TRIGGER_CODE = "s"
RESPONSE_CODES = {
    "a": "left_thumb",
    "b": "left_index",
    "c": "right_index",
    "d": "right_thumb",
}


def connect_sync_box(config):
    """Create and configure the SyncBox connection, with clear diagnostics."""
    try:
        sync_box = SyncBox(**config)
    except SyncBoxException as err:
        logging.error(f"Could not connect to the NNL SyncBox: {err}")
        print(
            "Could not connect to the NNL SyncBox.\n"
            "Checklist:\n"
            "  - Is the SyncBox connected via USB and powered on?\n"
            "  - Is its USB mode set to 'Serial' in the on-device menu?\n"
            "  - Is another program (e.g. a terminal) already holding the COM port open?\n"
        )
        raise
    return sync_box


def poll_events(sync_box, trigger_log, response_log, clock):
    """Non-blocking poll of everything the SyncBox has sent since the last call.

    Returns the number of scanner triggers seen in this poll.
    """
    try:
        chunk = sync_box.readCurrentInputBuffer()
    except SyncBoxException as err:
        logging.error(f"Lost connection to SyncBox: {err}")
        return 0

    n_triggers = 0
    for ch in chunk:
        t = clock.getTime()
        if ch == TRIGGER_CODE:
            n_triggers += 1
            trigger_log.append(t)
            logging.exp(f"SyncBox trigger #{len(trigger_log)} at {t:.4f}s")
        elif ch in RESPONSE_CODES:
            response_log.append((t, RESPONSE_CODES[ch]))
            logging.exp(f"SyncBox response '{RESPONSE_CODES[ch]}' at {t:.4f}s")
        else:
            logging.warning(f"Unrecognised byte from SyncBox: {ch!r}")
    return n_triggers


def wait_for_first_trigger(win, sync_box, clock):
    """Block (but stay responsive) until the first scanner trigger arrives."""
    waiting_text = visual.TextStim(win, text="Waiting for scanner trigger...", color="white")
    trigger_log = []
    response_log = []
    while not trigger_log:
        waiting_text.draw()
        win.flip()
        if poll_events(sync_box, trigger_log, response_log, clock):
            break
        if event.getKeys(["escape"]):
            raise KeyboardInterrupt("User aborted while waiting for first trigger")
        core.wait(0.005)
    return trigger_log, response_log


def main():
    win = visual.Window(fullscr=False, color="black", units="height")
    fixation = visual.TextStim(win, text="+", color="white", height=0.1)
    experiment_clock = core.Clock()

    sync_box = None
    try:
        sync_box = connect_sync_box(SYNC_BOX_CONFIG)

        print("Starting SyncBox session and waiting for scanner trigger...")
        sync_box.start()

        trigger_log, response_log = wait_for_first_trigger(win, sync_box, experiment_clock)
        print(f"First trigger detected at {trigger_log[0]:.4f}s - starting task")

        # --- Example task loop -----------------------------------------
        task_clock = core.Clock()
        aborted = False
        while task_clock.getTime() < RUN_DURATION:
            fixation.draw()
            win.flip()
            poll_events(sync_box, trigger_log, response_log, experiment_clock)
            if event.getKeys(["escape"]):
                aborted = True
                break

        print(
            f"{'Aborted' if aborted else 'Finished'} after "
            f"{len(trigger_log)} triggers and {len(response_log)} button responses."
        )

    except KeyboardInterrupt as err:
        print(f"Run aborted: {err}")
    except SyncBoxException as err:
        print(f"SyncBox error: {err}")
    finally:
        # Always try to leave the SyncBox and the window in a clean state,
        # even if something above raised an exception.
        if sync_box is not None:
            try:
                sync_box.stop()
            except SyncBoxException as err:
                logging.error(f"Error stopping SyncBox session: {err}")
            try:
                sync_box.close()  # also switches the SyncBox back to Manual mode
            except SyncBoxException as err:
                logging.error(f"Error closing SyncBox connection: {err}")
        win.close()
        core.quit()


if __name__ == "__main__":
    main()

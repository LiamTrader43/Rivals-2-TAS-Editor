"""Controller for the Rivals 2 TAS proxy.

Usage (Windows Python only; MSYS/Cygwin Pythons can't open the pipe):
    tools\tas.cmd                   interactive: Enter steps one frame
    tools\tas.cmd <command>         send one command and print the reply
    (or: py tools/tas.py ...)

Commands: pause, resume, step [n], status, hitboxes [on|off], trace on|off
          goto <frame>                 go to a movie frame (load the save state before it, replay to it)
          save                         a new branch at the current frame
          load [n]                     load branch n (or the selected one): it becomes the movie
          branches                     list the branches
          mode [ro|rw]                 show or set read-only (plays the movie) / read+write (records)
          project                      the open TAS project (.r2m)
          project save
          project new|open|saveas <path>
"""

import sys
import time

PIPE = r"\\.\pipe\Rivals2TAS"


def send(command):
    """Sends one command over the proxy's control pipe and returns its reply."""
    last_error = None
    for attempt in range(20):
        try:
            with open(PIPE, "r+b", buffering=0) as pipe:
                pipe.write(command.encode("utf-8"))
                return pipe.read(512).decode("utf-8", errors="replace")
        except FileNotFoundError:
            return "error: the game isn't running with the TAS tool loaded (run Rivals2TAS.exe)"
        except OSError as error:
            # The proxy serves one connection at a time; wait for the next.
            last_error = error
            time.sleep(0.05)
    return f"error: couldn't reach the control pipe ({last_error})"


def interactive():
    print("Rivals 2 TAS controller. Enter = step 1 frame, q = quit.")
    print("In game: Num9 pauses, then advances one frame per press. Num6 resumes.")
    print("         Num7 makes a new branch, Num8 loads the selected one.")
    print("         Num4 switches read-only (plays the movie) / read+write (records into it).")
    print("Commands: pause, resume, step [n], goto <frame>, save, load [n], branches,")
    print("          mode [ro|rw], status, hitboxes [on|off], trace on|off,")
    print("          project [save | new <path> | open <path> | saveas <path>]")
    while True:
        try:
            line = input("tas> ").strip()
        except (EOFError, KeyboardInterrupt):
            print()
            return
        if line in ("q", "quit", "exit"):
            return
        print(send(line or "step 1"))


def main():
    if sys.platform != "win32":
        # MSYS/Cygwin Pythons (e.g. devkitPro's python3) can't open Windows
        # named pipes.
        sys.exit(f"This needs the Windows Python, not {sys.executable}.\n"
                 "Run tools\\tas.cmd, or: py tools\\tas.py")
    if len(sys.argv) > 1:
        print(send(" ".join(sys.argv[1:])))
    else:
        interactive()


if __name__ == "__main__":
    main()

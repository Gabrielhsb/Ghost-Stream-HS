#!/bin/sh
# gsd.sh <ps5_drive args>: drive the Ghost Stream desktop preview (tools/ps5_drive.py in the PS5 React tree).
REACT=${PS5_REACT:-$HOME/Developer/gc/ps5-react-ghoststore}
export PS5_DRIVE_SOCKET=${PS5_DRIVE_SOCKET:-/tmp/gsd.sock}
exec python3 "$REACT/tools/ps5_drive.py" "$@"

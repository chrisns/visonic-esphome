#!/bin/sh
# The master oracle. Needs Python 3.14 or newer with Pillow (pyvisonic opens camera pictures with it).
# -B keeps bytecode out of third_party/.
PY="${ORACLE_PYTHON:-$(command -v python3.14 || command -v python3)}"
exec "$PY" -B "$(dirname "$0")/oracle.py" "$@"

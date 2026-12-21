#!/bin/bash
# Kept so existing callers and the pre-commit hook keep working. The check itself is leak_check.py.
exec python3 "$(dirname "$0")/leak_check.py" "$@"

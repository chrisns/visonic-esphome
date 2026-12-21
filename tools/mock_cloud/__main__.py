"""Entry point: 'python3 -B -m mock_cloud' from tools/, or 'python3 -B tools/mock_cloud'."""
import os
import sys

if __package__ in (None, ""):
    # run as a folder: make the package importable under its own name
    sys.dont_write_bytecode = True
    sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
    from mock_cloud.cli import main
else:
    from .cli import main

if __name__ == "__main__":
    sys.exit(main())

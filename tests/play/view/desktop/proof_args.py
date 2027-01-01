"""Parse a single externally supplied SHA-256 without falling back to recording mode."""
import argparse
import re


class Pin(argparse.Action):
    def __call__(self, parser, namespace, values, option_string=None):
        if getattr(namespace, self.dest) is not None:
            parser.error("repeated argument " + option_string)
        if not re.fullmatch(r"[a-fA-F0-9]{64}", values):
            parser.error("expected a SHA-256 for " + option_string)
        setattr(namespace, self.dest, values.lower())

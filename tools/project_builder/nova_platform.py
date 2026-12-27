"""Export, build or verify a Nova SDK platform application with Python 3.11+."""
import sys

if __name__ == "__main__":
    sys.dont_write_bytecode = True
    from nova_builder.platform import main

    sys.exit(main())

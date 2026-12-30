"""Descriptor compatibility tests for retired field names."""
from pathlib import Path
import sys
import unittest

from google.protobuf.descriptor_pb2 import FileDescriptorProto

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "script"))
from rpc_sdk import compatible


class Compatibility(unittest.TestCase):
    def test_retired_name(self):
        for nested in (False, True):
            old = FileDescriptorProto(package="sample")
            message = old.message_type.add(name="Outer")
            if nested:
                message = message.nested_type.add(name="Inner")
            message.reserved_name.append("retired")
            message.reserved_range.add(start=1, end=2)
            new = FileDescriptorProto()
            new.CopyFrom(old)
            compatible(old, new)
            target = new.message_type[0]
            if nested:
                target = target.nested_type[0]
            target.ClearField("reserved_name")
            target.field.add(name="retired", number=2, type=9)
            with self.assertRaisesRegex(ValueError, "Lost reserved field names"):
                compatible(old, new)


if __name__ == "__main__":
    unittest.main()
